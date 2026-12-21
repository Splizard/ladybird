/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/NonnullRefPtr.h>
#include <AK/RefCounted.h>
#include <AK/RefPtr.h>
#include <AK/Weakable.h>
#include <LibWebView/Export.h>

namespace WebView {

class DBusEventLoopConnection;

// A screen or window the user chose to share through the desktop's screen cast portal. The cast lasts as long as this
// does, or until the user ends it from the desktop.
class WEBVIEW_API ScreenCast
    : public RefCounted<ScreenCast>
    , public Weakable<ScreenCast> {
public:
    ScreenCast() = default;
    ~ScreenCast();

    // The PipeWire connection the portal opened, which shows the cast's node alone. Taken once.
    int take_pipewire_fd() { return exchange(m_pipewire_fd, -1); }
    u32 node_id() const { return m_node_id; }

    // The desktop ended the cast.
    Function<void()> on_closed;

    // Ends the cast, as destroying it does.
    void close();

    // For the portal's steps alone.
    void set_node_id(u32 node_id) { m_node_id = node_id; }
    void set_pipewire_fd(int fd) { m_pipewire_fd = fd; }
    void set_connection(NonnullRefPtr<DBusEventLoopConnection>);

private:
    RefPtr<DBusEventLoopConnection> m_connection;
    int m_pipewire_fd { -1 };
    u32 m_node_id { 0 };
};

// Asks the desktop to let the user choose a screen or window to share. A user who dismisses the desktop's choice has
// refused it.
WEBVIEW_API void start_screen_cast_through_portal(Function<void(ErrorOr<NonnullRefPtr<ScreenCast>>)>);

}
