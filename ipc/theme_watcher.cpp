// SPDX-License-Identifier: LGPL-3.0-or-later

#include "ipc/theme_watcher.h"

// Before any Qt header: wlroots uses `slots` as a field name.
#include "core/input.h"
#include "core/keybindings.h"
#include "core/server.h"
#include "desktop/decoration_bridge.h"
#include "desktop/toplevel.h"

#include "core/config.h"
#include "decoration/theme.h"
#include "desktop/app_icon.h"
#include "ipc/path_watcher.h"

#include <QApplication>
#include <QColor>
#include <QEvent>
#include <QFont>
#include <QIcon>
#include <QObject>
#include <QSettings>
#include <QTimer>
#include <forest-theme/foresttheme.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>

namespace {

double parse_theme_scale(const BiomeConfig &cfg, const char *key, double fallback) {
    const QVariant raw = cfg.value(QLatin1String(key));
    if (!raw.isValid()) {
        return fallback;
    }
    bool ok = false;
    const double val = raw.toDouble(&ok);
    if (!ok || !std::isfinite(val) || val <= 0.0) {
        return fallback;
    }
    return std::clamp(val, foresttheme::kMinUiScale, foresttheme::kMaxUiScale);
}

class PlatformThemeFilter : public QObject {
public:
    PlatformThemeFilter(std::function<void()> on_theme_change,
                        std::function<void()> on_font_change)
        : on_theme_change_(std::move(on_theme_change))
        , on_font_change_(std::move(on_font_change)) {}

    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::ThemeChange && on_theme_change_) {
            on_theme_change_();
        } else if (event->type() == QEvent::ApplicationFontChange && on_font_change_) {
            on_font_change_();
        }
        return QObject::eventFilter(watched, event);
    }

private:
    std::function<void()> on_theme_change_;
    std::function<void()> on_font_change_;
};

} // namespace

struct BiomeThemeWatcher {
    BiomeServer *server = nullptr;
    QString dir;
    QString name;
    QColor accent;
    double scale = 1.0;
    double text_scale = 0.0;
    QString icon_theme;
    QFont font;
    bool font_reload_pending = false;
    std::unique_ptr<PathWatcher> biome_conf_watcher;
    std::unique_ptr<PathWatcher> gtk_icon_watcher;
    std::unique_ptr<PlatformThemeFilter> platform_filter;

    ~BiomeThemeWatcher() {
        if (platform_filter && qApp != nullptr) {
            qApp->removeEventFilter(platform_filter.get());
        }
    }

    void reload_biome_conf() {
        const BiomeConfig fresh = load_biome_config();
        input_reload_touchpad_config(server, fresh);
        keybindings_reload(server, fresh);
        const QString new_dir = fresh.value(QStringLiteral("Theme/dir")).toString();
        const QString new_name = fresh.value(QStringLiteral("Theme/name")).toString();
        const QColor new_accent(fresh.value(QStringLiteral("Theme/accent")).toString());
        const double new_scale = parse_theme_scale(fresh, "Theme/scale", 1.0);
        const double new_text_scale = parse_theme_scale(fresh, "Theme/text_scale", 0.0);
        if (new_dir == dir && new_name == name && new_accent == accent
                && std::abs(new_scale - scale) <= 1e-6
                && std::abs(new_text_scale - text_scale) <= 1e-6) {
            return;
        }
        dir = new_dir;
        name = new_name;
        accent = new_accent;
        scale = new_scale;
        text_scale = new_text_scale;
        wlr_log(WLR_DEBUG, "theme-watcher: decoration theme -> '%s' (accent=%s, scale=%.2f, text_scale=%.2f)",
                qPrintable(name), accent.isValid() ? qPrintable(accent.name()) : "default",
                scale, text_scale);
        reload_decoration_theme(server, dir, name, accent, scale, text_scale);
    }

    void on_platform_theme_change() {
        const QString new_icon_theme = QIcon::themeName();
        if (new_icon_theme != icon_theme) {
            icon_theme = new_icon_theme;
            wlr_log(WLR_DEBUG, "theme-watcher: platform icon theme -> '%s'", qPrintable(icon_theme));
            toplevels_reload_icons(server);
        }
        const QFont new_font = QApplication::font();
        if (new_font != font) {
            font = new_font;
            wlr_log(WLR_DEBUG, "theme-watcher: platform font -> '%s'", qPrintable(font.toString()));
            reload_decoration_theme(server, dir, name, accent, scale, text_scale);
        }
    }

    // Re-polish after offscreen host resolves ApplicationFontChange so QSS picks up the new font.
    void on_platform_font_change() {
        if (font_reload_pending) {
            return;
        }
        font_reload_pending = true;
        QTimer::singleShot(0, platform_filter.get(), [this] {
            font_reload_pending = false;
            font = QApplication::font();
            reload_decoration_theme(server, dir, name, accent, scale, text_scale);
        });
    }

    void reload_gtk_icons() {
        if (apply_gtk_fallback_icon_theme()) {
            icon_theme = QIcon::themeName();
            wlr_log(WLR_DEBUG, "theme-watcher: gtk fallback icon theme -> '%s'", qPrintable(icon_theme));
            toplevels_reload_icons(server);
        }
    }
};

void theme_watcher_init(BiomeServer *server) {
    auto *w = new BiomeThemeWatcher;
    w->server = server;
    w->dir = biome_config().value(QStringLiteral("Theme/dir")).toString();
    w->name = biome_config().value(QStringLiteral("Theme/name")).toString();
    w->accent = QColor(biome_config().value(QStringLiteral("Theme/accent")).toString());
    w->scale = parse_theme_scale(biome_config(), "Theme/scale", 1.0);
    w->text_scale = parse_theme_scale(biome_config(), "Theme/text_scale", 0.0);
    biome_decoration::load_decoration_theme(w->dir, w->name, w->accent, w->scale, w->text_scale);

    const bool platform_owns_icons = init_icon_theme();
    w->icon_theme = QIcon::themeName();
    w->font = QApplication::font();

    QSettings user(QStringLiteral("Biome"), QStringLiteral("Biome"));
    user.setFallbacksEnabled(false);
    w->biome_conf_watcher = watch_path(user.fileName(), [w] { w->reload_biome_conf(); });

    w->platform_filter = std::make_unique<PlatformThemeFilter>(
        [w] { w->on_platform_theme_change(); },
        [w] { w->on_platform_font_change(); });
    qApp->installEventFilter(w->platform_filter.get());

    if (!platform_owns_icons) {
        w->gtk_icon_watcher = watch_path(gtk_icon_settings_path(), [w] { w->reload_gtk_icons(); });
    }

    server->theme_watcher = w;
}

void theme_watcher_finish(BiomeServer *server) {
    delete server->theme_watcher;
    server->theme_watcher = nullptr;
}
