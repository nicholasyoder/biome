// SPDX-License-Identifier: LGPL-3.0-or-later
//
// wlr_scene rounds both edges of a box, clients only round its length. At
// fractional scales the two can differ by a pixel, and the buffer is then
// resampled (blurry). A buffer that is too big is cropped while rendering
// (pixel_crop.h); one that is too small needs different geometry. Offsets are
// relative to the output.

#pragma once

// Physical length of the buffer a client draws at exactly `scale`.
int pixel_buffer_length(int length, float scale);

// Physical length wlr_scene draws a box at.
int pixel_drawn_length(int offset, int length, float scale);

// Drawn length minus buffer length: -1, 0 or 1. Only 1 can't be drawn sharp.
int pixel_excess(int offset, int length, float scale);

// The nearest offset (by 1 at quarter scales) that can be drawn sharp.
int pixel_sharp_offset(int offset, int length, float scale);

// The nearest offset (by 1 at quarter scales) where the drawn and buffer lengths
// are equal: for Biome's own overlays, which are neither cropped nor resized.
int pixel_exact_offset(int offset, int length, float scale);

// How far to move the start back, keeping the end, to be drawn sharp (1 at most
// at quarter scales; 0 if nothing within 3 helps).
int pixel_sharp_growth(int offset, int length, float scale);
