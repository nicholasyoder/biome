// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Authoritative cursor theme/size lookup: ~/.icons/default/index.theme
// ([Icon Theme] Inherits= and Size=, a Forest/Biome convention), falling back
// per field to XCURSOR_THEME / XCURSOR_SIZE and default size 24.

#pragma once

#include <QString>

#include <cstdint>

constexpr uint32_t kDefaultCursorSize = 24;

struct CursorThemeConfig {
    QString theme; // empty => pass nullptr to wlr_xcursor_manager_create ("default")
    uint32_t size = kDefaultCursorSize;

    bool operator==(const CursorThemeConfig &o) const {
        return theme == o.theme && size == o.size;
    }
};

QString default_cursor_index_path();

CursorThemeConfig read_cursor_theme_config(
    const QString &index_path, const char *env_theme, const char *env_size);

CursorThemeConfig load_cursor_theme_config();
