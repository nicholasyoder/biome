// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/output_color.h"

#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

extern "C" {
#include <wlr/backend/drm.h> // no C++ linkage guards of its own
}

#include <cstdlib>
#include <cstring>

namespace {

// Looks up a connector enum property by name; returns false if absent.
bool find_enum_prop(int fd, uint32_t connector_id, const char *name, const char *value_name,
                    uint32_t *prop_id, uint64_t *value) {
    drmModeObjectProperties *props = drmModeObjectGetProperties(fd, connector_id, DRM_MODE_OBJECT_CONNECTOR);
    if (props == nullptr) {
        return false;
    }
    bool found = false;
    for (uint32_t i = 0; i < props->count_props && !found; i++) {
        drmModePropertyRes *prop = drmModeGetProperty(fd, props->props[i]);
        if (prop == nullptr) {
            continue;
        }
        if (std::strcmp(prop->name, name) == 0) {
            for (int e = 0; e < prop->count_enums; e++) {
                if (std::strcmp(prop->enums[e].name, value_name) == 0) {
                    *prop_id = prop->prop_id;
                    *value = prop->enums[e].value;
                    found = true;
                    break;
                }
            }
        }
        drmModeFreeProperty(prop);
    }
    drmModeFreeObjectProperties(props);
    return found;
}

const wlr_output_image_description kHdrImageDescription = [] {
    wlr_output_image_description desc = {};
    desc.primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020;
    desc.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
    return desc;
}();

// Changing the description needs a modeset, which the setters don't allow by themselves.
void set_image_description(wlr_output_state *state, const wlr_output_image_description *desc) {
    state->allow_reconfiguration = true;
    wlr_output_state_set_image_description(state, desc);
}

} // namespace

bool color_management_init(BiomeServer *server) {
    if (!server->renderer->features.input_color_transform) {
        wlr_log(WLR_INFO, "color-management-v1 not advertised: renderer can't convert colors");
        return true;
    }
    const wp_color_manager_v1_render_intent render_intents[] = {
        WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL,
    };
    size_t transfer_functions_len = 0;
    auto *transfer_functions = wlr_color_manager_v1_transfer_function_list_from_renderer(
        server->renderer, &transfer_functions_len);
    size_t primaries_len = 0;
    auto *primaries = wlr_color_manager_v1_primaries_list_from_renderer(server->renderer, &primaries_len);

    wlr_color_manager_v1_options options = {};
    options.features.parametric = true;
    options.features.set_mastering_display_primaries = true;
    options.render_intents = render_intents;
    options.render_intents_len = 1;
    options.transfer_functions = transfer_functions;
    options.transfer_functions_len = transfer_functions_len;
    options.primaries = primaries;
    options.primaries_len = primaries_len;
    wlr_color_manager_v1 *manager = wlr_color_manager_v1_create(server->display, 2, &options);
    free(transfer_functions);
    free(primaries);
    if (manager == nullptr) {
        return false;
    }
    wlr_scene_set_color_manager_v1(server->scene, manager);
    return true;
}

bool output_supports_hdr(BiomeServer *server, const wlr_output *output) {
    return (output->supported_primaries & WLR_COLOR_NAMED_PRIMARIES_BT2020) &&
        (output->supported_transfer_functions & WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) &&
        server->renderer->features.output_color_transform;
}

bool output_state_set_hdr(wlr_output *output, wlr_output_state *state) {
    for (uint32_t format : {DRM_FORMAT_XRGB2101010, DRM_FORMAT_XRGB8888}) {
        wlr_output_state probe;
        wlr_output_state_init(&probe);
        wlr_output_state_set_render_format(&probe, format);
        set_image_description(&probe, &kHdrImageDescription);
        const bool ok = wlr_output_test_state(output, &probe);
        wlr_output_state_finish(&probe);
        if (ok) {
            wlr_output_state_set_render_format(state, format);
            set_image_description(state, &kHdrImageDescription);
            wlr_log(WLR_INFO, "output %s: enabling HDR (%d-bit)", output->name,
                    format == DRM_FORMAT_XRGB2101010 ? 10 : 8);
            return true;
        }
    }
    wlr_log(WLR_ERROR, "output %s: HDR rejected, staying SDR", output->name);
    if (output->image_description != nullptr) {
        set_image_description(state, nullptr);
    }
    return false;
}

void output_apply_rgb_range(BiomeServer *server, wlr_output *output, OutputConfig::RgbRange range) {
    const char *value_name = "Full";
    switch (range) {
    case OutputConfig::RgbRange::Automatic: value_name = "Automatic"; break;
    case OutputConfig::RgbRange::Limited: value_name = "Limited 16:235"; break;
    default: break;
    }
    if (server->session == nullptr || !wlr_output_is_drm(output)) {
        return;
    }
    uint32_t connector_id = wlr_drm_connector_get_id(output);

    // wlroots doesn't expose its master fd; the session's device fds are it.
    wlr_device *dev;
    wl_list_for_each(dev, &server->session->devices, link) {
        if (!drmIsMaster(dev->fd)) {
            continue;
        }
        uint32_t prop_id;
        uint64_t value;
        if (!find_enum_prop(dev->fd, connector_id, "Broadcast RGB", value_name, &prop_id, &value)) {
            continue;
        }
        if (drmModeObjectSetProperty(dev->fd, connector_id, DRM_MODE_OBJECT_CONNECTOR, prop_id, value) != 0) {
            wlr_log_errno(WLR_ERROR, "output %s: failed to set Broadcast RGB=%s", output->name, value_name);
        } else {
            wlr_log(WLR_INFO, "output %s: Broadcast RGB set to %s", output->name, value_name);
        }
        return;
    }
    wlr_log(WLR_DEBUG, "output %s: no Broadcast RGB property, leaving range as-is", output->name);
}
