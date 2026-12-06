/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Time.h>
#include <LibWebView/MediaSessionCoordinator.h>
#include <LibWebView/NowPlayingInfo.h>

typedef struct _GDBusConnection GDBusConnection;
typedef struct _GDBusNodeInfo GDBusNodeInfo;
typedef struct _GVariant GVariant;

namespace Ladybird {

// Shows the media session to the desktop as an MPRIS player on the session bus, which is where the desktop sends the
// media keys of keyboards and headsets. The player is only on the bus while there is a media session.
class MediaSessionPlatformBackendMPRIS final : public WebView::MediaSessionPlatformBackend {
public:
    MediaSessionPlatformBackendMPRIS();
    virtual ~MediaSessionPlatformBackendMPRIS() override;

    virtual void update(Optional<WebView::NowPlayingState> const&) override;

    void did_acquire_bus(GDBusConnection*);
    void handle_method_call(StringView interface, StringView method, GVariant* parameters);
    GVariant* property(StringView interface, StringView property) const;

private:
    WebView::NowPlayingInfo info_now() const;
    GVariant* changeable_player_properties() const;
    void publish_changes();
    void release_bus_name();
    void seek_to(double seconds);

    Optional<WebView::NowPlayingState> m_state;
    GDBusNodeInfo* m_introspection { nullptr };
    GDBusConnection* m_connection { nullptr };
    unsigned m_bus_name_owner_id { 0 };
    unsigned m_root_registration_id { 0 };
    unsigned m_player_registration_id { 0 };
    GVariant* m_published_properties { nullptr };
    Optional<double> m_published_elapsed_time;
    MonotonicTime m_published_elapsed_time_at { MonotonicTime::now() };
};

}
