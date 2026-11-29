// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Initial load and live reload of Biome's decoration theme (Biome.conf
// Theme/dir + Theme/name), platform-theme updates (QEvent::ThemeChange for
// icon theme and font), and the GTK3 fallback icon theme when no Qt platform
// theme supplies one.

#pragma once

struct BiomeServer;

void theme_watcher_init(BiomeServer *server);
void theme_watcher_finish(BiomeServer *server);
