// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Keyboard/seat plumbing: BiomeKeyboard signal handlers and new-input-
// device/seat-request wiring. Keybinding matching/dispatch itself (built-in
// compositor actions plus portal-registered shortcuts) lives in
// core/keybindings.h - see handle_key_press().

#pragma once

#include "core/server.h"

class BiomeConfig;

void input_init(BiomeServer *server);
void input_finish(BiomeServer *server);

// Re-advertises keyboard/touch after a device comes or goes.
void input_update_seat_capabilities(BiomeServer *server);

// Re-parses [Touchpad] from `config` and reapplies to connected touchpads if changed.
void input_reload_touchpad_config(BiomeServer *server, const BiomeConfig &config);

// Layout position of a surface's top-left corner; false if it isn't in an enabled scene tree.
bool surface_layout_origin(BiomeServer *server, wlr_surface *surface, double *x, double *y);
