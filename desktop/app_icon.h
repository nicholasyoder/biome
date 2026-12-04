// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Resolves window icons for decoration/'s titlebar and Alt-Tab switcher.
// Wayland clients resolve via app_id -> .desktop -> QIcon::fromTheme();
// Xwayland clients try _NET_WM_ICON first and fall back to WM_CLASS.
// Desktop-file rasters are cache-owned and shared by pointer across windows.

#pragma once

#include "decoration/renderer.h" // IconImage

#include <QString>
#include <QStringList>
#include <xcb/xcb_ewmh.h>

#include <memory>
#include <string>

using IconImagePtr = std::shared_ptr<const biome_decoration::IconImage>;

// Keeps the active QPlatformTheme's icon theme when it supplies an installed
// one (returning true so Qt's system-theme live reload stays active). Otherwise
// sets standard XDG search paths and falls back to gtk-3.0/settings.ini ->
// "hicolor" (returning false).
bool init_icon_theme();

// Path of the GTK3 fallback settings file ($XDG_CONFIG_HOME/gtk-3.0/settings.ini).
QString gtk_icon_settings_path();

// Re-reads gtk-3.0/settings.ini (falling back to "hicolor") and updates
// QIcon::setThemeName() if changed. Returns true when the theme changed.
bool apply_gtk_fallback_icon_theme();

// Drops cached app_id rasters and Qt's pixmap cache. Call on icon-theme change.
void clear_app_icon_cache();

// Resolves an app_id/WM_CLASS to a .desktop file across XDG application dirs.
QString find_desktop_file(const QString &app_id, const QStringList &app_dirs);

// Loads and rasterizes a single icon file with regular-file, size, and dimension bounds.
IconImagePtr load_icon_file(const QString &path);

// Cache-owned raster for app_id (null if unresolved).
IconImagePtr resolve_app_id_icon(const std::string &app_id);

// Client-supplied _NET_WM_ICON if present, else resolve_app_id_icon(wm_class).
IconImagePtr resolve_xwayland_icon(
    xcb_ewmh_connection_t *ewmh, xcb_window_t window, const std::string &wm_class);
