// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Loads and watches the cursor theme/size from ~/.icons/default/index.theme
// (Inherits= and Size=, falling back to XCURSOR_THEME/XCURSOR_SIZE).

#pragma once

struct BiomeServer;

// Call after cursor_init() and xwayland_init(). Performs the initial cursor load.
void cursor_theme_watcher_init(BiomeServer *server);
void cursor_theme_watcher_finish(BiomeServer *server);
