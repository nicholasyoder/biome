// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Automatic EDID-DPI default output scaling for unconfigured HiDPI displays.

#pragma once

#include <string_view>

// True for built-in laptop/tablet/handheld panels (eDP, LVDS, DSI).
bool is_internal_output(std::string_view name);

// Picks a 25%-step default scale in [1.0, 3.0] from mode resolution and EDID
// physical size, returning 1.0 when dimensions are missing or fail sanity guards.
double default_output_scale(const char *name, int pixel_width, int pixel_height,
                            int phys_width_mm, int phys_height_mm);
