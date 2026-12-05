// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Alt-Tab window switcher: previews an MRU snapshot frozen for the length of
// an Alt-hold, and focuses the selection on Alt release. Key matching lives in
// core/keybindings.cpp; rendering in decoration/switcher.cpp.

#pragma once

#include "desktop/toplevel.h"

// Creates the hidden panel/highlight scene nodes and delay timer.
void switcher_init(BiomeServer *server);
void switcher_finish(BiomeServer *server);

// Alt+Tab press: opens the switcher on the active workspace's windows, or
// moves the selection if already open.
void switcher_cycle(BiomeServer *server, bool reverse);

// Alt release: focuses (un-minimizing if needed) the selection and closes.
void switcher_commit(BiomeServer *server);

// Closes the switcher without focusing anything (e.g. workspace switched
// mid-hold).
void switcher_cancel(BiomeServer *server);

// Drops toplevel from an open switcher, closing it if nothing is left. Must
// run before a toplevel is freed.
void switcher_remove_toplevel(BiomeServer *server, BiomeToplevel *toplevel);

// Re-renders the switcher if currently open (e.g. after an icon reload).
void switcher_refresh(BiomeServer *server);
