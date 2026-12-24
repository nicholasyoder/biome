// SPDX-License-Identifier: LGPL-3.0-or-later

#pragma once

#include "core/server.h"

#include <vector>

// While alive, client buffers and decoration strips a pixel bigger than their
// box on this output are cropped by it instead of squeezed. Wrap only
// wlr_scene_output_build_state(): it writes src_box behind the scene's back, so
// nothing is damaged.
class PixelExactCrop {
public:
    explicit PixelExactCrop(wlr_scene_output *scene_output);
    ~PixelExactCrop();
    PixelExactCrop(const PixelExactCrop &) = delete;
    PixelExactCrop &operator=(const PixelExactCrop &) = delete;

private:
    struct Saved {
        wlr_scene_buffer *buffer;
        wlr_fbox src_box;
    };
    static void crop_buffer(wlr_scene_buffer *buffer, int sx, int sy, void *data);

    wlr_scene_output *scene_output_;
    std::vector<Saved> saved_;
};
