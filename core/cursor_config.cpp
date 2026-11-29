// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/cursor_config.h"

#include <QDir>
#include <QFile>
#include <QTextStream>

#include <cstdlib>

namespace {

uint32_t parse_positive_size(const char *str) {
    if (str == nullptr) {
        return 0;
    }
    int parsed = std::atoi(str);
    return parsed > 0 ? static_cast<uint32_t>(parsed) : 0;
}

} // namespace

QString default_cursor_index_path() {
    return QDir::homePath() + QStringLiteral("/.icons/default/index.theme");
}

CursorThemeConfig read_cursor_theme_config(
        const QString &index_path, const char *env_theme, const char *env_size) {
    CursorThemeConfig cfg;

    if (env_theme != nullptr && env_theme[0] != '\0') {
        cfg.theme = QString::fromLocal8Bit(env_theme).trimmed();
    }
    if (uint32_t env_sz = parse_positive_size(env_size); env_sz > 0) {
        cfg.size = env_sz;
    }

    // Read directly rather than via QSettings: QConfFile caches by mtime+size,
    // which misses same-second, same-length edits (e.g. Size=24 -> Size=32).
    QFile file(index_path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return cfg;
    }

    bool in_section = false;
    QTextStream in(&file);
    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith('#') || line.startsWith(';')) {
            continue;
        }
        if (line.startsWith('[') && line.endsWith(']')) {
            in_section = (line == QLatin1String("[Icon Theme]"));
            continue;
        }
        if (!in_section) {
            continue;
        }
        const qsizetype eq = line.indexOf('=');
        if (eq <= 0) {
            continue;
        }
        const QString key = line.left(eq).trimmed();
        const QString val = line.mid(eq + 1).trimmed();
        if (key == QLatin1String("Inherits")) {
            const QString first = val.section(',', 0, 0).trimmed();
            if (!first.isEmpty()) {
                cfg.theme = first;
            }
        } else if (key == QLatin1String("Size")) {
            bool ok = false;
            const int parsed_size = val.toInt(&ok);
            if (ok && parsed_size > 0) {
                cfg.size = static_cast<uint32_t>(parsed_size);
            }
        }
    }
    return cfg;
}

CursorThemeConfig load_cursor_theme_config() {
    return read_cursor_theme_config(
        default_cursor_index_path(), std::getenv("XCURSOR_THEME"), std::getenv("XCURSOR_SIZE"));
}
