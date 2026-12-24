// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/pixel_align.h"

#include <cmath>
#include <initializer_list>

constexpr int kMaxShift = 3;

int pixel_buffer_length(int length, float scale) {
    // wp-fractional-scale-v1 sends the scale in 120ths.
    return static_cast<int>(std::lround(length * (std::round(scale * 120.0) / 120.0)));
}

int pixel_drawn_length(int offset, int length, float scale) {
    // Same expressions as wlr_scene's scale_length().
    return static_cast<int>(std::round((offset + length) * scale) - std::round(offset * scale));
}

int pixel_excess(int offset, int length, float scale) {
    return pixel_drawn_length(offset, length, scale) - pixel_buffer_length(length, scale);
}

int pixel_sharp_offset(int offset, int length, float scale) {
    for (int shift = 0; shift <= kMaxShift; ++shift) {
        for (int candidate : {offset - shift, offset + shift}) {
            if (pixel_excess(candidate, length, scale) <= 0) {
                return candidate;
            }
        }
    }
    return offset;
}

int pixel_sharp_growth(int offset, int length, float scale) {
    for (int growth = 0; growth <= kMaxShift; ++growth) {
        if (pixel_excess(offset - growth, length + growth, scale) <= 0) {
            return growth;
        }
    }
    return 0;
}
