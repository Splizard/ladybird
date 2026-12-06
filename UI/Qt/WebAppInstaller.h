/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <LibURL/URL.h>

#include <QIcon>
#include <QString>

namespace Ladybird {

struct InstalledWebApp {
    // The desktop file that starts the app, which is all there is to remove to uninstall it.
    QString desktop_file_path;
};

// Whether a page at the URL can be installed as an app, which takes a website.
bool can_install_web_app(URL::URL const&);

// The name of the profile and of the desktop file of the app of the URL's website, which has one app.
QString web_app_profile_name(URL::URL const&);
QString web_app_id(URL::URL const&);

// The line of the desktop file that starts the app, in the quoting that desktop files take.
QString web_app_exec_line(QString const& executable_path, URL::URL const&);

// Adds the website to the desktop's applications, as an app that opens at the URL in a window and a profile of its
// own. Installing a website again replaces its app.
ErrorOr<InstalledWebApp> install_web_app(QString const& name, URL::URL const&, QIcon const&);

}
