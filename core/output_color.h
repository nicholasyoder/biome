// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Output colour: color-management-v1, HDR output state, DRM "Broadcast RGB".

#pragma once

#include "core/output_config.h"
#include "core/server.h"

// No-op on non-DRM backends or connectors without the property.
void output_apply_rgb_range(BiomeServer *server, wlr_output *output, OutputConfig::RgbRange range);

// Advertises color-management-v1 if the renderer can convert client colours
// (Vulkan only). Needs server->scene. False on allocation failure.
bool color_management_init(BiomeServer *server);

// Whether the output (per EDID) and renderer can do BT.2020 + PQ.
bool output_supports_hdr(BiomeServer *server, const wlr_output *output);

// Adds the HDR image description to `state`, 10-bit if accepted. If the output
// rejects HDR, clears any earlier description instead and returns false.
bool output_state_set_hdr(wlr_output *output, wlr_output_state *state);
