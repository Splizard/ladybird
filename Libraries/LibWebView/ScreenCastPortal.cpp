/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <AK/WeakPtr.h>
#include <LibCore/EventLoop.h>
#include <LibCore/System.h>
#include <LibWebView/DBusEventLoopConnection.h>
#include <LibWebView/ScreenCastPortal.h>

#include <dbus/dbus.h>

namespace WebView {

static constexpr auto portal_bus_name = "org.freedesktop.portal.Desktop";
static constexpr auto portal_object_path = "/org/freedesktop/portal/desktop";
static constexpr auto screen_cast_interface = "org.freedesktop.portal.ScreenCast";
static constexpr auto request_interface = "org.freedesktop.portal.Request";
static constexpr auto session_interface = "org.freedesktop.portal.Session";

static constexpr u32 response_success = 0;
static constexpr u32 response_cancelled_by_user = 1;

// https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.ScreenCast.html
static constexpr u32 source_type_monitor = 1;
static constexpr u32 source_type_window = 2;
static constexpr u32 cursor_mode_embedded = 2;

ScreenCast::~ScreenCast()
{
    close();
}

void ScreenCast::set_connection(NonnullRefPtr<DBusEventLoopConnection> connection)
{
    m_connection = move(connection);
}

void ScreenCast::close()
{
    if (m_pipewire_fd >= 0)
        (void)Core::System::close(exchange(m_pipewire_fd, -1));
    // The portal closes the session of a connection that goes, and the compositor stops casting with it.
    if (auto connection = move(m_connection)) {
        // The connection can't be closed from its own filter or reply.
        Core::deferred_invoke([connection] { connection->close(); });
    }
}

// The steps of starting a cast, which are each a call whose answer comes as a Response signal of a request object.
struct ScreenCastRequest : public RefCounted<ScreenCastRequest> {
    RefPtr<DBusEventLoopConnection> connection;
    ByteString portal_unique_name;
    ByteString sender_path_component;
    ByteString session_handle;
    u32 source_types { source_type_monitor | source_type_window };
    u32 cursor_modes { 0 };
    // The request objects whose Response is awaited, by path.
    HashMap<ByteString, Function<void(u32 response, DBusMessageIter* results)>> pending_responses;
    // Held until it is handed over, and watched after: the cast holds the connection, which holds this.
    RefPtr<ScreenCast> cast;
    WeakPtr<ScreenCast> handed_over_cast;
    Function<void(ErrorOr<NonnullRefPtr<ScreenCast>>)> on_complete;
    bool is_complete { false };
    u64 next_token { 0 };

    void fail(Error error)
    {
        if (is_complete)
            return;
        is_complete = true;
        pending_responses.clear();
        Core::deferred_invoke([self = NonnullRefPtr(*this), error = move(error)]() mutable {
            self->cast = nullptr;
            self->on_complete(move(error));
            self->connection->close();
            self->connection = nullptr;
            self->on_complete = nullptr;
        });
    }

    void succeed()
    {
        if (is_complete)
            return;
        is_complete = true;
        pending_responses.clear();
        cast->set_connection(*connection);
        connection = nullptr;
        handed_over_cast = cast->make_weak_ptr();
        Core::deferred_invoke([self = NonnullRefPtr(*this), cast = cast.release_nonnull()] {
            // The cast holds the connection from here on; the session's Closed signal still comes through this filter.
            self->on_complete(cast);
            self->on_complete = nullptr;
        });
    }

    void cast_was_closed()
    {
        // The holder may let go of the cast, and with it this connection, which must not close from its own filter.
        Core::deferred_invoke([weak_cast = handed_over_cast] {
            if (auto cast = weak_cast.strong_ref(); cast && cast->on_closed)
                cast->on_closed();
        });
    }

    ByteString new_token(StringView kind)
    {
        return ByteString::formatted("ladybird_{}{}", kind, next_token++);
    }

    ByteString request_path_for(ByteString const& token) const
    {
        return ByteString::formatted("{}/request/{}/{}", portal_object_path, sender_path_component, token);
    }
};

static void append_variant(DBusMessageIter& options, char const* key, int type, char const* signature, void const* value)
{
    DBusMessageIter entry;
    DBusMessageIter variant;
    dbus_message_iter_open_container(&options, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, signature, &variant);
    dbus_message_iter_append_basic(&variant, type, value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(&options, &entry);
}

static void append_string(DBusMessageIter& options, char const* key, ByteString const& value)
{
    auto const* characters = value.characters();
    append_variant(options, key, DBUS_TYPE_STRING, DBUS_TYPE_STRING_AS_STRING, &characters);
}

static void append_u32(DBusMessageIter& options, char const* key, u32 value)
{
    append_variant(options, key, DBUS_TYPE_UINT32, DBUS_TYPE_UINT32_AS_STRING, &value);
}

static void append_bool(DBusMessageIter& options, char const* key, bool value)
{
    dbus_bool_t boolean = value ? TRUE : FALSE;
    append_variant(options, key, DBUS_TYPE_BOOLEAN, DBUS_TYPE_BOOLEAN_AS_STRING, &boolean);
}

// Finds the key in an a{sv} and leaves the iterator in its variant.
static bool find_in_vardict(DBusMessageIter* dictionary, StringView wanted_key, DBusMessageIter& value)
{
    if (dbus_message_iter_get_arg_type(dictionary) != DBUS_TYPE_ARRAY)
        return false;
    DBusMessageIter entries;
    dbus_message_iter_recurse(dictionary, &entries);
    while (dbus_message_iter_get_arg_type(&entries) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&entries, &entry);
        char const* key = nullptr;
        if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&entry, &key);
            if (key && StringView { key, strlen(key) } == wanted_key && dbus_message_iter_next(&entry) && dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
                dbus_message_iter_recurse(&entry, &value);
                return true;
            }
        }
        dbus_message_iter_next(&entries);
    }
    return false;
}

static Optional<u32> u32_in_vardict(DBusMessageIter* dictionary, StringView key)
{
    DBusMessageIter value;
    if (!find_in_vardict(dictionary, key, value) || dbus_message_iter_get_arg_type(&value) != DBUS_TYPE_UINT32)
        return {};
    u32 result = 0;
    dbus_message_iter_get_basic(&value, &result);
    return result;
}

static Optional<ByteString> string_in_vardict(DBusMessageIter* dictionary, StringView key)
{
    DBusMessageIter value;
    if (!find_in_vardict(dictionary, key, value))
        return {};
    auto type = dbus_message_iter_get_arg_type(&value);
    if (type != DBUS_TYPE_STRING && type != DBUS_TYPE_OBJECT_PATH)
        return {};
    char const* result = nullptr;
    dbus_message_iter_get_basic(&value, &result);
    return ByteString { result };
}

// The node of the first stream of the streams a(ua{sv}) of Start's results.
static Optional<u32> first_stream_node(DBusMessageIter* results)
{
    DBusMessageIter streams;
    if (!find_in_vardict(results, "streams"sv, streams) || dbus_message_iter_get_arg_type(&streams) != DBUS_TYPE_ARRAY)
        return {};
    DBusMessageIter stream;
    dbus_message_iter_recurse(&streams, &stream);
    if (dbus_message_iter_get_arg_type(&stream) != DBUS_TYPE_STRUCT)
        return {};
    DBusMessageIter fields;
    dbus_message_iter_recurse(&stream, &fields);
    if (dbus_message_iter_get_arg_type(&fields) != DBUS_TYPE_UINT32)
        return {};
    u32 node_id = 0;
    dbus_message_iter_get_basic(&fields, &node_id);
    return node_id;
}

static DBusHandlerResult did_receive_message(DBusConnection*, DBusMessage* message, void* data)
{
    auto& request = *static_cast<ScreenCastRequest*>(data);
    if (dbus_message_is_signal(message, DBUS_INTERFACE_LOCAL, "Disconnected")) {
        if (!request.is_complete)
            request.fail(Error::from_string_literal("The session bus went away"));
        else
            request.cast_was_closed();
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    auto const* sender = dbus_message_get_sender(message);
    // A signal sent straight to this connection skips the match rules, so only the portal's own count.
    if (!sender || request.portal_unique_name.is_empty() || request.portal_unique_name != sender)
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    auto const* path = dbus_message_get_path(message);
    if (!path)
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    if (dbus_message_is_signal(message, session_interface, "Closed")) {
        if (request.session_handle == path) {
            if (!request.is_complete)
                request.fail(Error::from_string_literal("The desktop closed the screen cast session"));
            else
                request.cast_was_closed();
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    if (!dbus_message_is_signal(message, request_interface, "Response"))
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    auto on_response = request.pending_responses.take(path);
    if (!on_response.has_value())
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

    DBusMessageIter arguments;
    u32 response = 2;
    if (dbus_message_iter_init(message, &arguments) && dbus_message_iter_get_arg_type(&arguments) == DBUS_TYPE_UINT32) {
        dbus_message_iter_get_basic(&arguments, &response);
        dbus_message_iter_next(&arguments);
    }
    on_response.value()(response, &arguments);
    return DBUS_HANDLER_RESULT_HANDLED;
}

// Calls a method of the screen cast portal that answers with a request object, whose Response goes to the function.
static void call_with_request(ScreenCastRequest& request, char const* method, Function<void(DBusMessage*, DBusMessageIter& options)> append_arguments, Function<void(u32 response, DBusMessageIter* results)> on_response)
{
    auto token = request.new_token(ByteString { method }.to_lowercase());
    auto request_path = request.request_path_for(token);
    // The portal can answer before its reply to the call comes, so the answer is waited for before the call is made.
    request.pending_responses.set(request_path, move(on_response));

    auto* message = dbus_message_new_method_call(portal_bus_name, portal_object_path, screen_cast_interface, method);
    DBusMessageIter arguments;
    DBusMessageIter options;
    // The arguments before the options, then the options, which have the handle token among them.
    append_arguments(message, options);
    dbus_message_iter_init_append(message, &arguments);
    dbus_message_iter_open_container(&arguments, DBUS_TYPE_ARRAY, "{sv}", &options);
    append_string(options, "handle_token", token);
    append_arguments(nullptr, options);
    dbus_message_iter_close_container(&arguments, &options);

    auto was_sent = request.connection->send_with_reply(message, [request = NonnullRefPtr(request), request_path, method](DBusMessage& reply) {
        if (request->is_complete)
            return;
        if (dbus_message_get_type(&reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN) {
            auto const* error_name = dbus_message_get_error_name(&reply);
            warnln("The screen cast portal refused {}: {}", method, error_name ? error_name : "unknown error");
            request->fail(Error::from_string_literal("The screen cast portal refused a request"));
            return;
        }
        // A portal older than handle tokens makes up its own name for the request.
        char const* handle = nullptr;
        if (dbus_message_get_args(&reply, nullptr, DBUS_TYPE_OBJECT_PATH, &handle, DBUS_TYPE_INVALID) && handle && request_path != handle) {
            if (auto on_response = request->pending_responses.take(request_path); on_response.has_value())
                request->pending_responses.set(handle, on_response.release_value());
        }
    });
    dbus_message_unref(message);
    if (!was_sent)
        request.fail(Error::from_string_literal("Unable to reach the screen cast portal"));
}

static void open_pipewire_remote(ScreenCastRequest& request)
{
    auto* message = dbus_message_new_method_call(portal_bus_name, portal_object_path, screen_cast_interface, "OpenPipeWireRemote");
    auto const* session = request.session_handle.characters();
    dbus_message_append_args(message, DBUS_TYPE_OBJECT_PATH, &session, DBUS_TYPE_INVALID);
    DBusMessageIter arguments;
    DBusMessageIter options;
    dbus_message_iter_init_append(message, &arguments);
    dbus_message_iter_open_container(&arguments, DBUS_TYPE_ARRAY, "{sv}", &options);
    dbus_message_iter_close_container(&arguments, &options);
    auto was_sent = request.connection->send_with_reply(message, [request = NonnullRefPtr(request)](DBusMessage& reply) {
        if (request->is_complete)
            return;
        int fd = -1;
        if (dbus_message_get_type(&reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN || !dbus_message_get_args(&reply, nullptr, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_INVALID) || fd < 0) {
            request->fail(Error::from_string_literal("The screen cast portal gave no PipeWire connection"));
            return;
        }
        request->cast->set_pipewire_fd(fd);
        request->succeed();
    });
    dbus_message_unref(message);
    if (!was_sent)
        request.fail(Error::from_string_literal("Unable to reach the screen cast portal"));
}

static void start(ScreenCastRequest& request)
{
    call_with_request(
        request, "Start",
        [session = request.session_handle](DBusMessage* message, DBusMessageIter&) {
            if (!message)
                return;
            auto const* session_handle = session.characters();
            char const* parent_window = "";
            dbus_message_append_args(message, DBUS_TYPE_OBJECT_PATH, &session_handle, DBUS_TYPE_STRING, &parent_window, DBUS_TYPE_INVALID);
        },
        [request = NonnullRefPtr(request)](u32 response, DBusMessageIter* results) {
            if (response == response_cancelled_by_user) {
                request->fail(Error::from_errno(EPERM));
                return;
            }
            auto node_id = response == response_success ? first_stream_node(results) : Optional<u32> {};
            if (!node_id.has_value()) {
                request->fail(Error::from_string_literal("The screen cast portal started no stream"));
                return;
            }
            request->cast->set_node_id(*node_id);
            open_pipewire_remote(request);
        });
}

static void select_sources(ScreenCastRequest& request)
{
    call_with_request(
        request, "SelectSources",
        [&request](DBusMessage* message, DBusMessageIter& options) {
            if (message) {
                auto const* session_handle = request.session_handle.characters();
                dbus_message_append_args(message, DBUS_TYPE_OBJECT_PATH, &session_handle, DBUS_TYPE_INVALID);
                return;
            }
            auto types = request.source_types & (source_type_monitor | source_type_window);
            append_u32(options, "types", types ? types : source_type_monitor);
            append_bool(options, "multiple", false);
            // The pointer is part of what is shared, where the desktop can draw it into the pictures.
            if (request.cursor_modes & cursor_mode_embedded)
                append_u32(options, "cursor_mode", cursor_mode_embedded);
        },
        [request = NonnullRefPtr(request)](u32 response, DBusMessageIter*) {
            if (response == response_cancelled_by_user) {
                request->fail(Error::from_errno(EPERM));
                return;
            }
            if (response != response_success) {
                request->fail(Error::from_string_literal("The screen cast portal refused to choose a source"));
                return;
            }
            start(request);
        });
}

static void create_session(ScreenCastRequest& request)
{
    auto session_token = request.new_token("session"sv);
    call_with_request(
        request, "CreateSession",
        [session_token](DBusMessage* message, DBusMessageIter& options) {
            if (!message)
                append_string(options, "session_handle_token", session_token);
        },
        [request = NonnullRefPtr(request)](u32 response, DBusMessageIter* results) {
            auto session_handle = response == response_success ? string_in_vardict(results, "session_handle"sv) : Optional<ByteString> {};
            if (!session_handle.has_value()) {
                request->fail(Error::from_string_literal("The screen cast portal made no session"));
                return;
            }
            request->session_handle = session_handle.release_value();
            select_sources(request);
        });
}

static void read_capabilities(ScreenCastRequest& request)
{
    auto* message = dbus_message_new_method_call(portal_bus_name, portal_object_path, DBUS_INTERFACE_PROPERTIES, "GetAll");
    auto const* interface = screen_cast_interface;
    dbus_message_append_args(message, DBUS_TYPE_STRING, &interface, DBUS_TYPE_INVALID);
    auto was_sent = request.connection->send_with_reply(message, [request = NonnullRefPtr(request)](DBusMessage& reply) {
        if (request->is_complete)
            return;
        // A desktop without the screen cast portal says so here.
        if (dbus_message_get_type(&reply) != DBUS_MESSAGE_TYPE_METHOD_RETURN) {
            auto const* error_name = dbus_message_get_error_name(&reply);
            warnln("The desktop has no screen cast portal: {}", error_name ? error_name : "unknown error");
            request->fail(Error::from_string_literal("The desktop has no screen cast portal"));
            return;
        }
        if (auto const* sender = dbus_message_get_sender(&reply))
            request->portal_unique_name = sender;
        DBusMessageIter properties;
        if (dbus_message_iter_init(&reply, &properties)) {
            request->source_types = u32_in_vardict(&properties, "AvailableSourceTypes"sv).value_or(source_type_monitor);
            request->cursor_modes = u32_in_vardict(&properties, "AvailableCursorModes"sv).value_or(0);
        }
        create_session(request);
    });
    dbus_message_unref(message);
    if (!was_sent)
        request.fail(Error::from_string_literal("Unable to reach the screen cast portal"));
}

void start_screen_cast_through_portal(Function<void(ErrorOr<NonnullRefPtr<ScreenCast>>)> on_complete)
{
    DBusError error;
    dbus_error_init(&error);
    auto* connection = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!connection) {
        warnln("No session bus to reach the screen cast portal over: {}", error.message ? error.message : "unknown error");
        dbus_error_free(&error);
        on_complete(Error::from_string_literal("No session bus"));
        return;
    }

    auto request = adopt_ref(*new ScreenCastRequest);
    request->connection = DBusEventLoopConnection::adopt(connection);
    request->cast = adopt_ref(*new ScreenCast);
    request->on_complete = move(on_complete);
    request->sender_path_component = ByteString { dbus_bus_get_unique_name(connection) }.substring(1).replace("."sv, "_"sv);

    // The filter holds a reference that goes with the connection.
    request->ref();
    dbus_connection_add_filter(connection, did_receive_message, request.ptr(), [](void* data) { static_cast<ScreenCastRequest*>(data)->unref(); });
    auto response_match = ByteString::formatted("type='signal',sender='{}',interface='{}',member='Response'", portal_bus_name, request_interface);
    auto closed_match = ByteString::formatted("type='signal',sender='{}',interface='{}',member='Closed'", portal_bus_name, session_interface);
    dbus_bus_add_match(connection, response_match.characters(), nullptr);
    dbus_bus_add_match(connection, closed_match.characters(), nullptr);

    read_capabilities(request);
}

}
