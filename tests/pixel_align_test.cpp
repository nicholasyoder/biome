// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/pixel_align.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>

static int failures = 0;

static void expect(bool ok, const char *what, float scale, int offset, int length) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s (scale %g, offset %d, length %d)\n", what, scale, offset, length);
        ++failures;
    }
}

int main() {
    expect(pixel_excess(1, 401, 1.5f) == -1, "known crop", 1.5f, 1, 401);
    expect(pixel_excess(1, 401, 1.25f) == 1, "known stretch", 1.25f, 1, 401);

    for (float scale : {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 2.5f, 2.75f, 3.0f, 1.1f, 4.0f / 3.0f, 1.6f}) {
        const bool quarter = scale * 4 == static_cast<int>(scale * 4);
        const bool never_moves = scale * 2 == static_cast<int>(scale * 2);
        for (int offset = 4; offset < 130; ++offset) {
            for (int length = 300; length < 420; ++length) {
                const int excess = pixel_excess(offset, length, scale);
                expect(std::abs(excess) <= 1, "off by more than a pixel", scale, offset, length);

                const int moved = pixel_sharp_offset(offset, length, scale);
                expect(pixel_excess(moved, length, scale) <= 0, "still stretched", scale, offset, length);
                expect(excess > 0 || moved == offset, "moved needlessly", scale, offset, length);
                expect(!never_moves || moved == offset, "moved at a half scale", scale, offset, length);
                expect(!quarter || std::abs(moved - offset) <= 1, "moved too far", scale, offset, length);

                const int exact = pixel_exact_offset(offset, length, scale);
                expect(!quarter || pixel_excess(exact, length, scale) == 0, "not exact", scale, offset, length);
                expect(excess != 0 || exact == offset, "exact moved needlessly", scale, offset, length);
                expect(!quarter || std::abs(exact - offset) <= 1, "exact moved too far", scale, offset, length);

                const int growth = pixel_sharp_growth(offset, length, scale);
                // Other scales can need more than it's worth moving an edge.
                expect(!quarter || pixel_excess(offset - growth, length + growth, scale) <= 0,
                    "still stretched after growing", scale, offset, length);
                expect(!quarter || growth <= 1, "grew too far", scale, offset, length);
            }
        }
    }

    if (failures == 0) {
        std::printf("pixel_align: all tests passed\n");
    }
    return failures == 0 ? 0 : 1;
}
