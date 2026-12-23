// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Drawing tablets and pens (server->tablet): native tablet-v2 routing, pointer
// emulation for whatever can't take it, output mapping, and tablet pads.

#pragma once

#include "core/server.h"

void tablet_init(BiomeServer *server);
void tablet_finish(BiomeServer *server);

void tablet_new_device(BiomeServer *server, wlr_input_device *device);
void tablet_new_pad(BiomeServer *server, wlr_input_device *device);

// Makes the tool pressed on root's surface tree drive a move/resize grab about
// to begin; false if there is none.
bool tablet_begin_grab(BiomeServer *server, wlr_surface *root);

// Takes every tool off its surface (session lock); held presses are dropped.
void tablet_clear_focus(BiomeServer *server);

// Whether seat_client has a tool over one of its surfaces and may set the cursor.
bool tablet_may_set_cursor(BiomeServer *server, wlr_tablet_v2_tablet_tool *tool, wlr_seat_client *seat_client);
