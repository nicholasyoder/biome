// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Relays text-input-v3 (apps) to input-method-v2 (IBus, Fcitx, on-screen
// keyboards), including the IM's keyboard grab and candidate popups.

#pragma once

#include "core/server.h"

void text_input_init(BiomeServer *server);
void text_input_finish(BiomeServer *server);

// Offers a key event Biome didn't consume to the IM's keyboard grab; false if
// it belongs to the focused client. A release follows its press.
bool text_input_forward_key(BiomeServer *server, wlr_keyboard *keyboard, const wlr_keyboard_key_event *event);
bool text_input_forward_modifiers(BiomeServer *server, wlr_keyboard *keyboard);
void text_input_forget_keyboard(BiomeServer *server, wlr_keyboard *keyboard);

// True for the virtual keyboard a grabbing IM passes unused keys back through:
// Biome already handled the physical event, so it goes straight to the client.
bool text_input_is_passthrough_keyboard(BiomeServer *server, wlr_keyboard *keyboard);

// The seat's keyboard, or the physical one behind it while an IM passes keys
// through. Use for held keys and modifiers: the IM's copy lags behind.
wlr_keyboard *text_input_source_keyboard(BiomeServer *server);

// Repositions candidate popups after the focused window moved.
void text_input_update_popups(BiomeServer *server);
