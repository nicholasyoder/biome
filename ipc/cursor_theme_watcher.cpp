// SPDX-License-Identifier: LGPL-3.0-or-later

#include "ipc/cursor_theme_watcher.h"

#include "core/cursor.h"
#include "core/cursor_config.h"
#include "core/server.h"
#include "ipc/path_watcher.h"

#include <memory>

struct BiomeCursorWatcher {
    BiomeServer *server = nullptr;
    CursorThemeConfig config;
    std::unique_ptr<PathWatcher> watcher;

    void apply() {
        const QByteArray theme_utf8 = config.theme.toUtf8();
        wlr_log(WLR_DEBUG, "cursor-theme: applying '%s' size %u",
            config.theme.isEmpty() ? "(default)" : theme_utf8.constData(), config.size);
        cursor_reload_theme(server, config.theme.isEmpty() ? nullptr : theme_utf8.constData(), config.size);
    }

    void reload() {
        const CursorThemeConfig fresh = load_cursor_theme_config();
        if (fresh == config) {
            return;
        }
        config = fresh;
        apply();
    }
};

void cursor_theme_watcher_init(BiomeServer *server) {
    auto *w = new BiomeCursorWatcher;
    w->server = server;
    w->config = load_cursor_theme_config();
    w->apply();
    w->watcher = watch_path(default_cursor_index_path(), [w] { w->reload(); });
    server->cursor_watcher = w;
}

void cursor_theme_watcher_finish(BiomeServer *server) {
    delete server->cursor_watcher;
    server->cursor_watcher = nullptr;
}
