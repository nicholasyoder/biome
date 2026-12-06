// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Fuzz target for desktop/app_icon.cpp: .desktop file parsing, app_id path
// sanitization, bounded icon image decoding, and GTK icon settings fallback.

#include "tests/fuzz/fuzz.h"

#include "desktop/app_icon.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>

namespace {

constexpr int kExpectedIconSize = 96;

struct FuzzEnv {
    std::string root;
    QString apps_dir;
    QString desktop_path;
    QString icon_path;
    QString gtk_settings_path;
    QGuiApplication *app = nullptr;

    FuzzEnv() {
        qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &) {});

        char tmpl[] = "/tmp/biome-fuzz-icon.XXXXXX";
        char *dir = mkdtemp(tmpl);
        BIOME_FUZZ_CHECK(dir != nullptr);
        root = dir;

        const QString qroot = QString::fromLocal8Bit(dir);
        apps_dir = qroot + QStringLiteral("/apps");
        const QString cfg_dir = qroot + QStringLiteral("/cfg");
        const QString gtk_dir = cfg_dir + QStringLiteral("/gtk-3.0");
        BIOME_FUZZ_CHECK(QDir().mkpath(apps_dir));
        BIOME_FUZZ_CHECK(QDir().mkpath(gtk_dir));

        setenv("XDG_CONFIG_HOME", cfg_dir.toLocal8Bit().constData(), 1);
        desktop_path = apps_dir + QStringLiteral("/fuzz.desktop");
        icon_path = qroot + QStringLiteral("/icon.dat");
        gtk_settings_path = gtk_dir + QStringLiteral("/settings.ini");

        static int argc = 3;
        static char arg0[] = "fuzz_app_icon";
        static char arg1[] = "-platform";
        static char arg2[] = "offscreen";
        static char *argv[] = {arg0, arg1, arg2, nullptr};
        app = new QGuiApplication(argc, argv);
    }

    ~FuzzEnv() {
        delete app;
        if (!root.empty()) {
            QDir(QString::fromLocal8Bit(root.c_str())).removeRecursively();
        }
    }
};

FuzzEnv &env() {
    static FuzzEnv instance;
    return instance;
}

bool write_bytes(const QString &path, const uint8_t *data, size_t size) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    if (size > 0) {
        const qint64 written = f.write(reinterpret_cast<const char *>(data), static_cast<qint64>(size));
        if (written != static_cast<qint64>(size)) {
            return false;
        }
    }
    f.close();
    return true;
}

bool is_unsafe_app_id(const QString &id) {
    return id.isEmpty() || id == QLatin1String(".")
        || id.contains(QLatin1Char('/')) || id.contains(QLatin1Char('\\'))
        || id.contains(QLatin1String("..")) || id.contains(QChar(0));
}

void check_desktop_result(const QString &id, const QString &result, const QString &apps_dir) {
    if (is_unsafe_app_id(id)) {
        BIOME_FUZZ_CHECK(result.isEmpty());
    }
    if (!result.isEmpty()) {
        BIOME_FUZZ_CHECK(result.startsWith(apps_dir + QLatin1Char('/')));
        BIOME_FUZZ_CHECK(!result.contains(QLatin1String("..")));
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FuzzEnv &e = env();
    if (size == 0) {
        return 0;
    }

    const uint8_t mode = data[0] % 3;
    const uint8_t *payload = data + 1;
    const size_t payload_size = std::min<size_t>(size - 1, 64 * 1024);

    if (mode == 0) {
        // .desktop file parsing & StartupWMClass lookup.
        BIOME_FUZZ_CHECK(write_bytes(e.desktop_path, payload, payload_size));
        const QStringList dirs{e.apps_dir};

        const QString r1 = find_desktop_file(QStringLiteral("fuzz"), dirs);
        check_desktop_result(QStringLiteral("fuzz"), r1, e.apps_dir);

        const QString r2 = find_desktop_file(QStringLiteral("Fuzz.desktop"), dirs);
        check_desktop_result(QStringLiteral("Fuzz.desktop"), r2, e.apps_dir);

        const size_t id_len = std::min<size_t>(payload_size, 64);
        const QString candidate = QString::fromUtf8(
            reinterpret_cast<const char *>(payload), static_cast<qsizetype>(id_len));
        const QString r3 = find_desktop_file(candidate, dirs);
        check_desktop_result(candidate, r3, e.apps_dir);
    } else if (mode == 1) {
        // Bounded image decoding via QImageReader.
        BIOME_FUZZ_CHECK(write_bytes(e.icon_path, payload, payload_size));
        const IconImagePtr img = load_icon_file(e.icon_path);
        if (img != nullptr) {
            BIOME_FUZZ_CHECK(img->size == kExpectedIconSize);
            BIOME_FUZZ_CHECK(img->pixels.size() == static_cast<size_t>(kExpectedIconSize * kExpectedIconSize * 4));
        }
    } else {
        // Untrusted app_id path-safety + GTK fallback settings.ini parsing.
        const QString raw_id = QString::fromUtf8(
            reinterpret_cast<const char *>(payload),
            static_cast<qsizetype>(std::min<size_t>(payload_size, 256)));
        const QString r = find_desktop_file(raw_id, QStringList{e.apps_dir});
        check_desktop_result(raw_id, r, e.apps_dir);

        BIOME_FUZZ_CHECK(write_bytes(e.gtk_settings_path, payload, payload_size));
        (void)apply_gtk_fallback_icon_theme();
    }

    return 0;
}
