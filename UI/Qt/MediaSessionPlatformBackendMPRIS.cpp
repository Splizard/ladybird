/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/Math.h>
#include <UI/Qt/MediaSessionPlatformBackendMPRIS.h>

#include <gio/gio.h>
#include <unistd.h>

namespace Ladybird {

static constexpr auto OBJECT_PATH = "/org/mpris/MediaPlayer2";
static constexpr auto ROOT_INTERFACE = "org.mpris.MediaPlayer2";
static constexpr auto PLAYER_INTERFACE = "org.mpris.MediaPlayer2.Player";
static constexpr auto TRACK_OBJECT_PATH = "/org/ladybird/Ladybird/MediaSession";
static constexpr i64 MICROSECONDS_PER_SECOND = 1'000'000;
// A position further than this from where playback would have carried the last published one is a seek.
static constexpr double SEEK_TOLERANCE_IN_SECONDS = 1.0;

static constexpr auto INTROSPECTION_XML = R"xml(
<node>
  <interface name="org.mpris.MediaPlayer2">
    <method name="Raise"/>
    <method name="Quit"/>
    <property name="CanQuit" type="b" access="read"/>
    <property name="CanRaise" type="b" access="read"/>
    <property name="HasTrackList" type="b" access="read"/>
    <property name="Identity" type="s" access="read"/>
    <property name="DesktopEntry" type="s" access="read"/>
    <property name="SupportedUriSchemes" type="as" access="read"/>
    <property name="SupportedMimeTypes" type="as" access="read"/>
  </interface>
  <interface name="org.mpris.MediaPlayer2.Player">
    <method name="Next"/>
    <method name="Previous"/>
    <method name="Pause"/>
    <method name="PlayPause"/>
    <method name="Stop"/>
    <method name="Play"/>
    <method name="Seek">
      <arg name="Offset" type="x" direction="in"/>
    </method>
    <method name="SetPosition">
      <arg name="TrackId" type="o" direction="in"/>
      <arg name="Position" type="x" direction="in"/>
    </method>
    <method name="OpenUri">
      <arg name="Uri" type="s" direction="in"/>
    </method>
    <signal name="Seeked">
      <arg name="Position" type="x"/>
    </signal>
    <property name="PlaybackStatus" type="s" access="read"/>
    <property name="Rate" type="d" access="read"/>
    <property name="Metadata" type="a{sv}" access="read"/>
    <property name="Volume" type="d" access="read"/>
    <property name="Position" type="x" access="read"/>
    <property name="MinimumRate" type="d" access="read"/>
    <property name="MaximumRate" type="d" access="read"/>
    <property name="CanGoNext" type="b" access="read"/>
    <property name="CanGoPrevious" type="b" access="read"/>
    <property name="CanPlay" type="b" access="read"/>
    <property name="CanPause" type="b" access="read"/>
    <property name="CanSeek" type="b" access="read"/>
    <property name="CanControl" type="b" access="read"/>
  </interface>
</node>
)xml";

static void did_call_method(GDBusConnection*, char const*, char const*, char const* interface, char const* method, GVariant* parameters, GDBusMethodInvocation* invocation, gpointer backend)
{
    static_cast<MediaSessionPlatformBackendMPRIS*>(backend)->handle_method_call({ interface, strlen(interface) }, { method, strlen(method) }, parameters);
    g_dbus_method_invocation_return_value(invocation, nullptr);
}

static GVariant* did_get_property(GDBusConnection*, char const*, char const*, char const* interface, char const* property, GError** error, gpointer backend)
{
    auto* value = static_cast<MediaSessionPlatformBackendMPRIS*>(backend)->property({ interface, strlen(interface) }, { property, strlen(property) });
    if (!value)
        g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY, "No property %s", property);
    return value;
}

static constexpr GDBusInterfaceVTable INTERFACE_VTABLE = { did_call_method, did_get_property, nullptr, {} };

static void did_acquire_bus(GDBusConnection* connection, char const*, gpointer backend)
{
    static_cast<MediaSessionPlatformBackendMPRIS*>(backend)->did_acquire_bus(connection);
}

MediaSessionPlatformBackendMPRIS::MediaSessionPlatformBackendMPRIS()
    : m_introspection(g_dbus_node_info_new_for_xml(INTROSPECTION_XML, nullptr))
{
    VERIFY(m_introspection);
}

MediaSessionPlatformBackendMPRIS::~MediaSessionPlatformBackendMPRIS()
{
    release_bus_name();
    g_dbus_node_info_unref(m_introspection);
}

void MediaSessionPlatformBackendMPRIS::did_acquire_bus(GDBusConnection* connection)
{
    m_connection = G_DBUS_CONNECTION(g_object_ref(connection));
    m_root_registration_id = g_dbus_connection_register_object(connection, OBJECT_PATH, g_dbus_node_info_lookup_interface(m_introspection, ROOT_INTERFACE), &INTERFACE_VTABLE, this, nullptr, nullptr);
    m_player_registration_id = g_dbus_connection_register_object(connection, OBJECT_PATH, g_dbus_node_info_lookup_interface(m_introspection, PLAYER_INTERFACE), &INTERFACE_VTABLE, this, nullptr, nullptr);
    m_published_properties = g_variant_ref_sink(changeable_player_properties());
    m_published_elapsed_time = info_now().elapsed_time;
    m_published_elapsed_time_at = MonotonicTime::now();
}

void MediaSessionPlatformBackendMPRIS::release_bus_name()
{
    if (m_connection) {
        if (m_root_registration_id != 0)
            g_dbus_connection_unregister_object(m_connection, m_root_registration_id);
        if (m_player_registration_id != 0)
            g_dbus_connection_unregister_object(m_connection, m_player_registration_id);
        g_object_unref(m_connection);
        m_connection = nullptr;
    }
    m_root_registration_id = 0;
    m_player_registration_id = 0;
    if (m_bus_name_owner_id != 0)
        g_bus_unown_name(m_bus_name_owner_id);
    m_bus_name_owner_id = 0;
    if (m_published_properties)
        g_variant_unref(m_published_properties);
    m_published_properties = nullptr;
    m_published_elapsed_time.clear();
}

WebView::NowPlayingInfo MediaSessionPlatformBackendMPRIS::info_now() const
{
    return WebView::now_playing_info_for(m_state, MonotonicTime::now());
}

void MediaSessionPlatformBackendMPRIS::update(Optional<WebView::NowPlayingState> const& state)
{
    m_state = state;
    if (!m_state.has_value()) {
        release_bus_name();
        return;
    }
    if (m_bus_name_owner_id == 0) {
        // Every browser process of a user is a player of its own, so each is named after its process, as the MPRIS
        // specification asks of players that can run more than once.
        auto bus_name = ByteString::formatted("org.mpris.MediaPlayer2.ladybird.instance{}", getpid());
        m_bus_name_owner_id = g_bus_own_name(G_BUS_TYPE_SESSION, bus_name.characters(), G_BUS_NAME_OWNER_FLAGS_NONE, Ladybird::did_acquire_bus, nullptr, nullptr, this, nullptr);
        return;
    }
    publish_changes();
}

void MediaSessionPlatformBackendMPRIS::publish_changes()
{
    if (!m_connection)
        return;

    auto* properties = g_variant_ref_sink(changeable_player_properties());
    if (g_variant_equal(properties, m_published_properties)) {
        g_variant_unref(properties);
    } else {
        g_variant_unref(m_published_properties);
        m_published_properties = properties;
        auto* parameters = g_variant_new("(s@a{sv}as)", PLAYER_INTERFACE, properties, nullptr);
        g_dbus_connection_emit_signal(m_connection, nullptr, OBJECT_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged", parameters, nullptr);
    }

    // The position is not announced as it advances, only when it is not where playback would have carried it.
    auto info = info_now();
    auto now = MonotonicTime::now();
    auto expected_elapsed_time = m_published_elapsed_time;
    if (expected_elapsed_time.has_value() && info.playback_status == WebView::NowPlayingPlaybackStatus::Playing)
        *expected_elapsed_time += (now - m_published_elapsed_time_at).to_seconds_f64() * info.playback_rate.value_or(1.0);
    if (info.elapsed_time.has_value() && expected_elapsed_time.has_value() && AK::fabs(*info.elapsed_time - *expected_elapsed_time) > SEEK_TOLERANCE_IN_SECONDS) {
        auto position = static_cast<gint64>(*info.elapsed_time * MICROSECONDS_PER_SECOND);
        g_dbus_connection_emit_signal(m_connection, nullptr, OBJECT_PATH, PLAYER_INTERFACE, "Seeked", g_variant_new("(x)", position), nullptr);
    }
    m_published_elapsed_time = info.elapsed_time;
    m_published_elapsed_time_at = now;
}

static GVariant* metadata_for(WebView::NowPlayingInfo const& info)
{
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&builder, "{sv}", "mpris:trackid", g_variant_new_object_path(TRACK_OBJECT_PATH));
    g_variant_builder_add(&builder, "{sv}", "xesam:title", g_variant_new_string(info.title.to_byte_string().characters()));
    if (!info.artist.is_empty()) {
        auto artist = info.artist.to_byte_string();
        char const* artists[] = { artist.characters(), nullptr };
        g_variant_builder_add(&builder, "{sv}", "xesam:artist", g_variant_new_strv(artists, 1));
    }
    if (!info.album.is_empty())
        g_variant_builder_add(&builder, "{sv}", "xesam:album", g_variant_new_string(info.album.to_byte_string().characters()));
    if (info.duration.has_value())
        g_variant_builder_add(&builder, "{sv}", "mpris:length", g_variant_new_int64(static_cast<gint64>(*info.duration * MICROSECONDS_PER_SECOND)));
    return g_variant_builder_end(&builder);
}

static char const* playback_status_name(WebView::NowPlayingPlaybackStatus status)
{
    switch (status) {
    case WebView::NowPlayingPlaybackStatus::Playing:
        return "Playing";
    case WebView::NowPlayingPlaybackStatus::Paused:
        return "Paused";
    case WebView::NowPlayingPlaybackStatus::Stopped:
        return "Stopped";
    }
    VERIFY_NOT_REACHED();
}

static constexpr Array CHANGEABLE_PLAYER_PROPERTIES = { "PlaybackStatus"sv, "Rate"sv, "Metadata"sv, "CanGoNext"sv, "CanGoPrevious"sv, "CanSeek"sv };

GVariant* MediaSessionPlatformBackendMPRIS::changeable_player_properties() const
{
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("a{sv}"));
    for (auto name : CHANGEABLE_PLAYER_PROPERTIES)
        g_variant_builder_add(&builder, "{sv}", name.characters_without_null_termination(), property({ PLAYER_INTERFACE, strlen(PLAYER_INTERFACE) }, name));
    return g_variant_builder_end(&builder);
}

GVariant* MediaSessionPlatformBackendMPRIS::property(StringView interface, StringView property) const
{
    if (interface == StringView { ROOT_INTERFACE, strlen(ROOT_INTERFACE) }) {
        if (property.is_one_of("CanQuit"sv, "CanRaise"sv, "HasTrackList"sv))
            return g_variant_new_boolean(false);
        if (property == "Identity"sv)
            return g_variant_new_string("Ladybird");
        if (property == "DesktopEntry"sv)
            return g_variant_new_string(g_get_prgname() ? g_get_prgname() : "org.ladybird.Ladybird");
        if (property.is_one_of("SupportedUriSchemes"sv, "SupportedMimeTypes"sv))
            return g_variant_new_strv(nullptr, 0);
        return nullptr;
    }

    auto info = info_now();
    if (property == "PlaybackStatus"sv)
        return g_variant_new_string(playback_status_name(info.playback_status));
    if (property == "Rate"sv) {
        // A player's rate is never zero: a paused one says so with its status.
        auto rate = info.playback_rate.value_or(1.0);
        return g_variant_new_double(rate > 0 ? rate : 1.0);
    }
    if (property == "Metadata"sv)
        return metadata_for(info);
    if (property == "Volume"sv)
        return g_variant_new_double(1.0);
    if (property == "Position"sv)
        return g_variant_new_int64(static_cast<gint64>(info.elapsed_time.value_or(0) * MICROSECONDS_PER_SECOND));
    if (property.is_one_of("MinimumRate"sv, "MaximumRate"sv))
        return g_variant_new_double(1.0);
    if (property == "CanGoNext"sv)
        return g_variant_new_boolean(info.commands.next_track);
    if (property == "CanGoPrevious"sv)
        return g_variant_new_boolean(info.commands.previous_track);
    if (property == "CanSeek"sv)
        return g_variant_new_boolean(info.commands.change_playback_position);
    // NB: Playing and pausing are always offered, as a page without handlers for them still has media to play and pause.
    if (property.is_one_of("CanPlay"sv, "CanPause"sv, "CanControl"sv))
        return g_variant_new_boolean(true);
    return nullptr;
}

void MediaSessionPlatformBackendMPRIS::seek_to(double seconds)
{
    auto info = info_now();
    if (!info.commands.change_playback_position || !on_action)
        return;
    on_action(Web::Bindings::MediaSessionAction::Seekto, {}, clamp(seconds, 0.0, *info.duration), {});
}

void MediaSessionPlatformBackendMPRIS::handle_method_call(StringView interface, StringView method, GVariant* parameters)
{
    using Web::Bindings::MediaSessionAction;
    if (!m_state.has_value() || !on_action || interface != StringView { PLAYER_INTERFACE, strlen(PLAYER_INTERFACE) })
        return;

    auto info = info_now();
    if (method == "Play"sv) {
        on_action(MediaSessionAction::Play, {}, {}, {});
    } else if (method == "Pause"sv) {
        on_action(MediaSessionAction::Pause, {}, {}, {});
    } else if (method == "PlayPause"sv) {
        auto is_playing = info.playback_status == WebView::NowPlayingPlaybackStatus::Playing;
        on_action(is_playing ? MediaSessionAction::Pause : MediaSessionAction::Play, {}, {}, {});
    } else if (method == "Stop"sv) {
        on_action(info.commands.stop ? MediaSessionAction::Stop : MediaSessionAction::Pause, {}, {}, {});
    } else if (method == "Next"sv) {
        if (info.commands.next_track)
            on_action(MediaSessionAction::Nexttrack, {}, {}, {});
    } else if (method == "Previous"sv) {
        if (info.commands.previous_track)
            on_action(MediaSessionAction::Previoustrack, {}, {}, {});
    } else if (method == "Seek"sv) {
        gint64 offset = 0;
        g_variant_get(parameters, "(x)", &offset);
        if (info.elapsed_time.has_value())
            seek_to(*info.elapsed_time + static_cast<double>(offset) / MICROSECONDS_PER_SECOND);
    } else if (method == "SetPosition"sv) {
        char const* track = nullptr;
        gint64 position = 0;
        g_variant_get(parameters, "(&ox)", &track, &position);
        if (StringView { track, strlen(track) } == StringView { TRACK_OBJECT_PATH, strlen(TRACK_OBJECT_PATH) })
            seek_to(static_cast<double>(position) / MICROSECONDS_PER_SECOND);
    }
}

}
