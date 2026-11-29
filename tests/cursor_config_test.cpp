// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/cursor_config.h"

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

void write_text(const QString &path, const char *text) {
    QFile f(path);
    expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text), "open index.theme");
    QTextStream(&f) << text;
}

} // namespace

int main() {
    QTemporaryDir dir;
    const QString missing = dir.filePath(QStringLiteral("missing.theme"));
    const QString present = dir.filePath(QStringLiteral("index.theme"));

    {
        auto c = read_cursor_theme_config(missing, nullptr, nullptr);
        expect(c.theme.isEmpty() && c.size == kDefaultCursorSize, "missing file, no env -> defaults");
    }
    {
        auto c = read_cursor_theme_config(missing, "Adwaita", "32");
        expect(c.theme == QStringLiteral("Adwaita") && c.size == 32, "missing file -> XCURSOR_* fallback");
    }
    {
        auto c = read_cursor_theme_config(missing, "", "0");
        expect(c.theme.isEmpty() && c.size == kDefaultCursorSize, "empty/zero env -> defaults");
        c = read_cursor_theme_config(missing, nullptr, "-8");
        expect(c.size == kDefaultCursorSize, "negative XCURSOR_SIZE -> default");
        c = read_cursor_theme_config(missing, nullptr, "bogus");
        expect(c.size == kDefaultCursorSize, "bogus XCURSOR_SIZE -> default");
    }
    {
        write_text(present, "[Icon Theme]\nInherits=breeze_cursors\nSize=36\n");
        auto c = read_cursor_theme_config(present, "Adwaita", "24");
        expect(c.theme == QStringLiteral("breeze_cursors") && c.size == 36,
            "index.theme overrides XCURSOR_THEME and XCURSOR_SIZE");
    }
    {
        write_text(present, "[Icon Theme]\nInherits=breeze_cursors,Adwaita\n");
        auto c = read_cursor_theme_config(present, "Other", "32");
        expect(c.theme == QStringLiteral("breeze_cursors") && c.size == 32,
            "comma-list Inherits takes first; missing Size falls back to XCURSOR_SIZE");
    }
    {
        write_text(present, "[Icon Theme]\nSize=48\n");
        auto c = read_cursor_theme_config(present, "Adwaita", "24");
        expect(c.theme == QStringLiteral("Adwaita") && c.size == 48,
            "missing Inherits falls back to XCURSOR_THEME; Size overrides env");
    }
    {
        write_text(present, "[Icon Theme]\nInherits=breeze_cursors\nSize=0\n");
        auto c = read_cursor_theme_config(present, nullptr, "30");
        expect(c.theme == QStringLiteral("breeze_cursors") && c.size == 30,
            "non-positive Size ignored in favor of XCURSOR_SIZE");
    }

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("cursor_config: all passed");
    return EXIT_SUCCESS;
}
