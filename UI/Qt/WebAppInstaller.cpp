/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/System.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/WebAppInstaller.h>

#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QStandardPaths>

namespace Ladybird {

static constexpr int WEB_APP_ICON_SIZE = 256;
// NB: A profile's name is part of the path of a socket, which has little room.
static constexpr qsizetype WEB_APP_SLUG_MAXIMUM_LENGTH = 48;

bool can_install_web_app(URL::URL const& url)
{
    return url.scheme().is_one_of("http"sv, "https"sv) && url.host().has_value();
}

// The website's host, in what the name of a profile may hold: lowercase ASCII letters, digits, '_' and '-'.
static QString web_app_slug(URL::URL const& url)
{
    auto host = qstring_from_ak_string(url.serialized_host()).toLower();

    QString slug;
    for (auto character : host) {
        auto is_allowed = (character >= u'a' && character <= u'z') || (character >= u'0' && character <= u'9') || character == u'_';
        slug.append(is_allowed ? character : QChar { u'-' });
    }
    slug.truncate(WEB_APP_SLUG_MAXIMUM_LENGTH);
    return slug;
}

QString web_app_profile_name(URL::URL const& url)
{
    return QStringLiteral("app-%1").arg(web_app_slug(url));
}

QString web_app_id(URL::URL const& url)
{
    return QStringLiteral("org.ladybird.Ladybird.app.%1").arg(web_app_slug(url));
}

// https://specifications.freedesktop.org/desktop-entry-spec/latest/exec-variables.html
static QString quoted_exec_argument(QString argument)
{
    // NB: A percent sign begins a field code anywhere in the line, and a backslash is an escape of the desktop file's
    //     strings before it is one of the quoted argument's.
    argument.replace(u'\\', QStringLiteral("\\\\\\\\"));
    for (auto character : { u'"', u'`', u'$' })
        argument.replace(character, QStringLiteral("\\\\%1").arg(character));
    argument.replace(u'%', QStringLiteral("%%"));
    return QStringLiteral("\"%1\"").arg(argument);
}

QString web_app_exec_line(QString const& executable_path, URL::URL const& url)
{
    QStringList arguments {
        quoted_exec_argument(executable_path),
        quoted_exec_argument(QStringLiteral("--profile=%1").arg(web_app_profile_name(url))),
        quoted_exec_argument(QStringLiteral("--app-id=%1").arg(web_app_id(url))),
        quoted_exec_argument(QStringLiteral("--app=%1").arg(qstring_from_ak_string(url.serialize()))),
    };
    return arguments.join(u' ');
}

// What a desktop file's string value may hold of a name: one line.
static QString desktop_file_string(QString value)
{
    value.replace(u'\\', QStringLiteral("\\\\"));
    value.replace(u'\n', u' ');
    value.replace(u'\r', u' ');
    return value.simplified();
}

static ErrorOr<void> write_file(QString const& path, QByteArray const& contents)
{
    QSaveFile file { path };
    if (!file.open(QIODevice::WriteOnly) || file.write(contents) != contents.size() || !file.commit())
        return Error::from_string_literal("Unable to write the app's files");
    return {};
}

ErrorOr<InstalledWebApp> install_web_app(QString const& name, URL::URL const& url, QIcon const& icon)
{
    if (!can_install_web_app(url))
        return Error::from_string_literal("Only a website can be installed as an app");

    auto executable_path = TRY(Core::System::current_executable_path());
    auto id = web_app_id(url);

    auto applications_directory = QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation);
    auto icons_directory = QDir { QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) }.filePath(QStringLiteral("icons/hicolor/%1x%1/apps").arg(WEB_APP_ICON_SIZE));
    if (applications_directory.isEmpty() || !QDir {}.mkpath(applications_directory) || !QDir {}.mkpath(icons_directory))
        return Error::from_string_literal("Unable to create the directories of the desktop's applications");

    // NB: A website's icon is usually smaller than an app's, and the desktop expects the size its directory names.
    auto icon_name = QStringLiteral("org.ladybird.Ladybird");
    if (auto pixmap = icon.pixmap(WEB_APP_ICON_SIZE, WEB_APP_ICON_SIZE); !pixmap.isNull()) {
        auto image = pixmap.toImage().scaled(WEB_APP_ICON_SIZE, WEB_APP_ICON_SIZE, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        auto icon_path = QDir { icons_directory }.filePath(QStringLiteral("%1.png").arg(id));
        if (image.save(icon_path, "PNG"))
            icon_name = id;
    }

    QStringList lines {
        QStringLiteral("[Desktop Entry]"),
        QStringLiteral("Type=Application"),
        QStringLiteral("Version=1.4"),
        QStringLiteral("Name=%1").arg(desktop_file_string(name)),
        QStringLiteral("Comment=%1").arg(desktop_file_string(qstring_from_ak_string(url.serialize()))),
        QStringLiteral("Icon=%1").arg(icon_name),
        QStringLiteral("Exec=%1").arg(web_app_exec_line(QFile::decodeName(executable_path.characters()), url)),
        QStringLiteral("Categories=Network;"),
        QStringLiteral("Terminal=false"),
        QStringLiteral("StartupNotify=true"),
        QStringLiteral("StartupWMClass=%1").arg(id),
        QString {},
    };

    auto desktop_file_path = QDir { applications_directory }.filePath(QStringLiteral("%1.desktop").arg(id));
    TRY(write_file(desktop_file_path, lines.join(u'\n').toUtf8()));
    return InstalledWebApp { .desktop_file_path = desktop_file_path };
}

}
