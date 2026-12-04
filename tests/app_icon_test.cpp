// SPDX-License-Identifier: LGPL-3.0-or-later

#include "desktop/app_icon.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QTextStream>

#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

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

    // Path traversal and invalid app_id characters rejected.
    expect(find_desktop_file(QStringLiteral("../sys/firefox"), dirs).isEmpty(),
        "path separators in app_id rejected");
    expect(find_desktop_file(QStringLiteral(".."), dirs).isEmpty(),
        "dotdot app_id rejected");
    expect(find_desktop_file(QStringLiteral("foo..bar"), dirs).isEmpty(),
        "embedded dotdot in app_id rejected");
    expect(find_desktop_file(QStringLiteral("a/b"), dirs).isEmpty(),
        "slash in app_id rejected");
    expect(find_desktop_file(QStringLiteral("a\\b"), dirs).isEmpty(),
        "backslash in app_id rejected");
    expect(find_desktop_file(QStringLiteral("."), dirs).isEmpty(),
        "single dot app_id rejected");
    expect(find_desktop_file(QString::fromLatin1("fire\0fox", 8), dirs).isEmpty(),
        "embedded NUL in app_id rejected");
    expect(resolve_app_id_icon("../sys/firefox") == nullptr,
        "resolve_app_id_icon rejects path traversal");
    expect(resolve_app_id_icon("foo..bar") == nullptr,
        "resolve_app_id_icon rejects dotdot");

    // Non-regular and oversized .desktop files are ignored without blocking.
    const QString fifo_path = root.filePath(QStringLiteral("evil.fifo"));
    expect(::mkfifo(QFile::encodeName(fifo_path).constData(), 0600) == 0, "create fifo");
    const QString fifo_desktop = user_dir + QStringLiteral("/fifo-app.desktop");
    expect(::mkfifo(QFile::encodeName(fifo_desktop).constData(), 0600) == 0, "create fifo desktop");
    expect(::symlink(QFile::encodeName(fifo_path).constData(),
               QFile::encodeName(user_dir + QStringLiteral("/sym-fifo.desktop")).constData()) == 0,
        "symlink fifo desktop");
    expect(::symlink("/dev/zero",
               QFile::encodeName(user_dir + QStringLiteral("/dev-zero.desktop")).constData()) == 0,
        "symlink /dev/zero desktop");
    expect(::symlink("/dev/null",
               QFile::encodeName(user_dir + QStringLiteral("/dev-null.desktop")).constData()) == 0,
        "symlink /dev/null desktop");
    {
        QFile huge(user_dir + QStringLiteral("/huge.desktop"));
        expect(huge.open(QIODevice::WriteOnly | QIODevice::Truncate), "open huge desktop");
        huge.write("[Desktop Entry]\nName=Huge\nIcon=huge\n# ");
        huge.write(QByteArray(1024 * 1024 + 64, 'x'));
    }
    expect(find_desktop_file(QStringLiteral("fifo-app"), dirs).isEmpty(),
        "FIFO .desktop file skipped without blocking");
    expect(find_desktop_file(QStringLiteral("sym-fifo"), dirs).isEmpty(),
        "symlink-to-FIFO .desktop file skipped");
    expect(find_desktop_file(QStringLiteral("dev-zero"), dirs).isEmpty(),
        "symlink-to-/dev/zero .desktop file skipped");
    expect(find_desktop_file(QStringLiteral("dev-null"), dirs).isEmpty(),
        "symlink-to-/dev/null .desktop file skipped");
    expect(find_desktop_file(QStringLiteral("huge"), dirs).isEmpty(),
        "oversized .desktop file rejected");
    // StartupWMClass scan survives FIFOs/devices/oversized entries in the same dir.
    expect(find_desktop_file(QStringLiteral("orca"), dirs) == orca_ide,
        "StartupWMClass scan unaffected by non-regular desktop entries");

    // A FIFO shadowing a real .desktop in a higher-precedence dir is ignored.
    expect(::symlink(QFile::encodeName(fifo_path).constData(),
               QFile::encodeName(user_dir + QStringLiteral("/firefox.desktop")).constData()) == 0,
        "symlink firefox fifo");
    expect(find_desktop_file(QStringLiteral("firefox"), dirs) == firefox_sys,
        "FIFO in higher-precedence dir falls through to regular .desktop");

    // Icon file loading: valid PNG/SVG, symlinks, FIFOs/devices, size and dimension caps.
    const QString ok_png = root.filePath(QStringLiteral("ok.png"));
    {
        QImage img(32, 32, QImage::Format_ARGB32);
        img.fill(Qt::red);
        expect(img.save(ok_png, "PNG"), "save ok.png");
    }
    IconImagePtr loaded_png = load_icon_file(ok_png);
    expect(loaded_png != nullptr && loaded_png->size == 96 && loaded_png->pixels.size() == 96u * 96u * 4u,
        "valid PNG icon loads and rasterizes to 96x96");

    const QString sym_png = root.filePath(QStringLiteral("sym.png"));
    expect(::symlink(QFile::encodeName(ok_png).constData(), QFile::encodeName(sym_png).constData()) == 0,
        "symlink valid PNG");
    expect(load_icon_file(sym_png) != nullptr, "symlink to regular PNG icon loads");

    const QString ok_svg = root.filePath(QStringLiteral("ok.svg"));
    {
        QFile f(ok_svg);
        expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "open ok.svg");
        f.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\">"
                "<rect width=\"24\" height=\"24\" fill=\"#2080ff\"/></svg>");
    }
    IconImagePtr loaded_svg = load_icon_file(ok_svg);
    expect(loaded_svg != nullptr && loaded_svg->size == 96, "valid SVG icon loads");

    const QString sym_fifo_icon = root.filePath(QStringLiteral("sym-fifo.png"));
    expect(::symlink(QFile::encodeName(fifo_path).constData(), QFile::encodeName(sym_fifo_icon).constData()) == 0,
        "symlink fifo icon");
    expect(load_icon_file(fifo_path) == nullptr, "FIFO icon rejected without blocking");
    expect(load_icon_file(sym_fifo_icon) == nullptr, "symlink-to-FIFO icon rejected");
    expect(load_icon_file(QStringLiteral("/dev/zero")) == nullptr, "/dev/zero icon rejected");
    expect(load_icon_file(root.path()) == nullptr, "directory rejected as icon");

    const QString huge_icon = root.filePath(QStringLiteral("huge.png"));
    {
        QFile f(huge_icon);
        expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "open huge.png");
        expect(f.resize(8 * 1024 * 1024 + 1), "resize huge.png over 8 MiB");
    }
    expect(load_icon_file(huge_icon) == nullptr, "icon file over 8 MiB rejected");

    const QString wide_png = root.filePath(QStringLiteral("4097x16.png"));
    {
        QImage img(4097, 16, QImage::Format_Mono);
        img.fill(0);
        expect(img.save(wide_png, "PNG"), "save 4097x16.png");
    }
    expect(load_icon_file(wide_png) == nullptr, "4097px-wide PNG rejected");

    const QString boundary_png = root.filePath(QStringLiteral("4096x16.png"));
    {
        QImage img(4096, 16, QImage::Format_Mono);
        img.fill(0);
        expect(img.save(boundary_png, "PNG"), "save 4096x16.png");
    }
    expect(load_icon_file(boundary_png) != nullptr, "4096px-wide PNG accepted at boundary");

    const QString huge_svg = root.filePath(QStringLiteral("huge.svg"));
    {
        QFile f(huge_svg);
        expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "open huge.svg");
        f.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"5000\" height=\"5000\">"
                "<rect width=\"5000\" height=\"5000\" fill=\"red\"/></svg>");
    }
    expect(load_icon_file(huge_svg) == nullptr, "5000x5000 SVG rejected");

    // End-to-end resolve_app_id_icon() through XDG_DATA_HOME with absolute & traversal Icon=.
    const QString data_home = root.filePath(QStringLiteral("xdg-data"));
    const QString app_dir = data_home + QStringLiteral("/applications");
    expect(QDir().mkpath(app_dir), "create xdg-data/applications");
    write_desktop(app_dir, "abs-ok.desktop",
        QStringLiteral("[Desktop Entry]\nName=Ok\nIcon=%1\n").arg(ok_png).toUtf8().constData());
    write_desktop(app_dir, "abs-fifo.desktop",
        QStringLiteral("[Desktop Entry]\nName=Fifo\nIcon=%1\n").arg(sym_fifo_icon).toUtf8().constData());
    write_desktop(app_dir, "abs-wide.desktop",
        QStringLiteral("[Desktop Entry]\nName=Wide\nIcon=%1\n").arg(wide_png).toUtf8().constData());
    write_desktop(app_dir, "rel-trav.desktop",
        "[Desktop Entry]\nName=Trav\nIcon=../../evil\n");
    ::setenv("XDG_DATA_HOME", QFile::encodeName(data_home).constData(), 1);
    ::setenv("XDG_DATA_DIRS", QFile::encodeName(data_home).constData(), 1);
    clear_app_icon_cache();
    expect(resolve_app_id_icon("abs-ok") != nullptr, "resolve_app_id_icon loads valid absolute icon");
    expect(resolve_app_id_icon("abs-fifo") == nullptr, "resolve_app_id_icon rejects FIFO absolute icon");
    expect(resolve_app_id_icon("abs-wide") == nullptr, "resolve_app_id_icon rejects >4096px absolute icon");
    expect(resolve_app_id_icon("rel-trav") == nullptr, "resolve_app_id_icon rejects traversal theme icon");

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("app_icon: all passed");
    return EXIT_SUCCESS;
}
