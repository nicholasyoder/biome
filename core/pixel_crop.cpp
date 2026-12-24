// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/pixel_crop.h"

#include "core/pixel_align.h"
#include "decoration/renderer.h"
#include "desktop/decoration_bridge.h"

#include <cmath>

PixelExactCrop::PixelExactCrop(wlr_scene_output *scene_output) : scene_output_(scene_output) {
    const float scale = scene_output->output->scale;
    if (scale != std::floor(scale)) {
        wlr_scene_node_for_each_buffer(&scene_output->scene->tree.node, crop_buffer, this);
    }
}

PixelExactCrop::~PixelExactCrop() {
    for (const Saved &saved : saved_) {
        saved.buffer->src_box = saved.src_box;
    }
}

void PixelExactCrop::crop_buffer(wlr_scene_buffer *buffer, int sx, int sy, void *data) {
    auto *self = static_cast<PixelExactCrop *>(data);
    const float scale = self->scene_output_->output->scale;
    const wlr_fbox src = buffer->src_box;
    // Only buffers drawn at exactly this output's scale, by a client or as a decoration strip.
    bool keep_right = false, keep_bottom = false;
    if (wlr_scene_surface_try_from_buffer(buffer) != nullptr) {
        if (buffer->transform != WL_OUTPUT_TRANSFORM_NORMAL ||
                src.width != pixel_buffer_length(buffer->dst_width, scale) ||
                src.height != pixel_buffer_length(buffer->dst_height, scale)) {
            return;
        }
    } else if (const auto strip = decoration_strip_of(buffer)) {
        if (src.width != biome_decoration::strip_pixels(buffer->dst_width, scale) ||
                src.height != biome_decoration::strip_pixels(buffer->dst_height, scale)) {
            return;
        }
        keep_right = biome_decoration::strip_outer_right(*strip);
        keep_bottom = biome_decoration::strip_outer_bottom(*strip);
    } else {
        return;
    }
    const bool crop_x = src.width > 1 &&
        pixel_drawn_length(sx - self->scene_output_->x, buffer->dst_width, scale) < src.width;
    const bool crop_y = src.height > 1 &&
        pixel_drawn_length(sy - self->scene_output_->y, buffer->dst_height, scale) < src.height;
    if (crop_x || crop_y) {
        self->saved_.push_back({buffer, src});
        buffer->src_box = {src.x + (crop_x && keep_right), src.y + (crop_y && keep_bottom),
            src.width - crop_x, src.height - crop_y};
    }
}
