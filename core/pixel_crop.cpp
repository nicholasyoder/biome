// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/pixel_crop.h"

#include "core/pixel_align.h"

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
    // Only buffers a client drew at exactly this output's scale.
    if (wlr_scene_surface_try_from_buffer(buffer) == nullptr || buffer->transform != WL_OUTPUT_TRANSFORM_NORMAL ||
            src.width != pixel_buffer_length(buffer->dst_width, scale) ||
            src.height != pixel_buffer_length(buffer->dst_height, scale)) {
        return;
    }
    const bool crop_x = src.width > 1 && pixel_excess(sx - self->scene_output_->x, buffer->dst_width, scale) < 0;
    const bool crop_y = src.height > 1 && pixel_excess(sy - self->scene_output_->y, buffer->dst_height, scale) < 0;
    if (crop_x || crop_y) {
        self->saved_.push_back({buffer, src});
        buffer->src_box.width -= crop_x;
        buffer->src_box.height -= crop_y;
    }
}
