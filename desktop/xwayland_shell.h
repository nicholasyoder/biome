// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Xwayland: managed toplevel surface lifecycle (mirrors xdg_shell.h's
// managed-toplevel handling) and override-redirect (unmanaged) surfaces
// (menus, tooltips, DnD icons - positioned by their own client, never part
// of server->toplevels).

#pragma once

#include "core/server.h"

// Starts Xwayland (lazily - the actual Xwayland process only spawns once a
// client tries to connect) and wires its listeners. Optional: if it fails
// to start (e.g. Xwayland isn't installed), Biome keeps running as a
// Wayland-only compositor - logs its own error and leaves server->xwayland.wlr
// null in that case.
void xwayland_init(BiomeServer *server, wlr_compositor *compositor);
void xwayland_finish(BiomeServer *server);

// Re-parents mapped override-redirect surfaces above a fullscreen window
// (layers.fullscreen) or back to layers.toplevels. Call after a fullscreen change.
void unmanaged_update_layers(BiomeServer *server);

// Applies server->cursor_mgr's default cursor to Xwayland (no-op if Xwayland
// isn't enabled; wlroots queues it if Xwayland hasn't started yet).
void xwayland_set_cursor(BiomeServer *server);
