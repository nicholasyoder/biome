// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/gamma.h"

void gamma_init(BiomeServer *server) {
    server->gamma_manager = wlr_gamma_control_manager_v1_create(server->display);
    // The scene folds ramps into its frame commits and drops its listeners itself.
    wlr_scene_set_gamma_control_manager_v1(server->scene, server->gamma_manager);
}

void gamma_reapply(BiomeServer *server, wlr_output *output) {
    if (server->gamma_manager == nullptr) {
        return;
    }
    wlr_gamma_control_manager_v1_set_gamma_event event = {};
    event.output = output;
    event.control = wlr_gamma_control_manager_v1_get_control(server->gamma_manager, output);
    // A null control resets to the default ramp.
    wl_signal_emit_mutable(&server->gamma_manager->events.set_gamma, &event);
}
