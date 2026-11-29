// SPDX-License-Identifier: LGPL-3.0-or-later

#include "desktop/app_icon.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>

#include <cstdio>
#include <cstdlib>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

QString write_desktop(const QString &dir, const char *name, const char *text) {
    const QString path = dir + QLatin1Char('/') + QString::fromLatin1(name);
    QFile f(path);
    expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text), "open .desktop");
    QTextStream(&f) << text;
    return path;
}

} // namespace

int main() {
    QTemporaryDir root;
    const QString user_dir = root.filePath(QStringLiteral("user"));
    const QString sys_dir = root.filePath(QStringLiteral("sys"));
    expect(QDir().mkpath(user_dir) && QDir().mkpath(sys_dir), "create test dirs");
    const QStringList dirs{user_dir, sys_dir};

    // Visible exact match wins over StartupWMClass.
    const QString firefox_sys = write_desktop(sys_dir, "firefox.desktop",
        "[Desktop Entry]\nName=Firefox\nIcon=firefox\n");
    write_desktop(user_dir, "my-browser.desktop",
        "[Desktop Entry]\nName=My Browser\nIcon=custom\nStartupWMClass=firefox\n");
    expect(find_desktop_file(QStringLiteral("firefox"), dirs) == firefox_sys,
        "visible exact match beats StartupWMClass");
    expect(find_desktop_file(QStringLiteral("firefox.desktop"), dirs) == firefox_sys,
        "trailing .desktop suffix is stripped");

    // Lowercase exact filename fallback.
    const QString code_sys = write_desktop(sys_dir, "code.desktop",
        "[Desktop Entry]\nName=Code\nIcon=code\n");
    expect(find_desktop_file(QStringLiteral("Code"), dirs) == code_sys,
        "lowercase exact filename fallback");

    // Visible StartupWMClass beats a NoDisplay=true exact match (Orca IDE vs GNOME Orca).
    write_desktop(sys_dir, "orca.desktop",
        "[Desktop Entry]\nName=Orca\nIcon=orca\nNoDisplay=true\n");
    const QString orca_ide = write_desktop(user_dir, "orca-ide.desktop",
        "[Desktop Entry]\nName=Orca IDE\nIcon=orca-ide\nStartupWMClass=orca\n");
    expect(find_desktop_file(QStringLiteral("orca"), dirs) == orca_ide,
        "visible StartupWMClass beats NoDisplay=true exact match");

    // Case-insensitive StartupWMClass fallback.
    expect(find_desktop_file(QStringLiteral("Orca"), dirs) == orca_ide,
        "case-insensitive StartupWMClass fallback");

    // NoDisplay=true exact match still resolves when no visible app claims it.
    const QString helper = write_desktop(sys_dir, "portal-helper.desktop",
        "[Desktop Entry]\nName=Helper\nIcon=helper\nNoDisplay=true\n");
    expect(find_desktop_file(QStringLiteral("portal-helper"), dirs) == helper,
        "NoDisplay=true exact match resolves as fallback");

    // Hidden=true in user dir shadows system dir entry as deleted.
    write_desktop(sys_dir, "removed.desktop",
        "[Desktop Entry]\nName=Removed\nIcon=removed\nStartupWMClass=removed-cls\n");
    write_desktop(user_dir, "removed.desktop",
        "[Desktop Entry]\nName=Removed\nHidden=true\n");
    expect(find_desktop_file(QStringLiteral("removed"), dirs).isEmpty(),
        "Hidden=true shadows exact match in lower-precedence dir");
    expect(find_desktop_file(QStringLiteral("removed-cls"), dirs).isEmpty(),
        "Hidden=true shadows StartupWMClass in lower-precedence dir");

    // Keys under [Desktop Action ...] do not override [Desktop Entry].
    const QString actions = write_desktop(sys_dir, "actionapp.desktop",
        "[Desktop Entry]\nName=ActionApp\nIcon=actionapp\nStartupWMClass=act-main\n"
        "\n[Desktop Action New]\nName=New\nStartupWMClass=act-other\nNoDisplay=true\n");
    expect(find_desktop_file(QStringLiteral("act-main"), dirs) == actions,
        "[Desktop Entry] StartupWMClass read before [Desktop Action]");
    expect(find_desktop_file(QStringLiteral("act-other"), dirs).isEmpty(),
        "[Desktop Action] StartupWMClass ignored");

    // Path traversal rejected.
    expect(find_desktop_file(QStringLiteral("../sys/firefox"), dirs).isEmpty(),
        "path separators in app_id rejected");

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("app_icon: all passed");
    return EXIT_SUCCESS;
}
