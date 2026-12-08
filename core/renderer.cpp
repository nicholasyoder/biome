// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/renderer.h"

#include "core/cursor.h"
#include "core/log.h"
#include "core/output.h"
#include "core/touch.h"
#include "desktop/decoration_bridge.h"
#include "desktop/foreign_toplevel.h"
#include "desktop/layer_shell.h"
#include "desktop/switcher.h"
#include "desktop/toplevel.h"
#include "desktop/window_menu.h"

#include <algorithm>

namespace {

constexpr int kInitialRetryMs = 250;
constexpr int kMaxRetryMs = 5000;

void do_renderer_recreate(BiomeServer *server);

void cancel_retry_timer(BiomeServer *server) {
    if (server->renderer_recovery.retry_timer != nullptr) {
        wl_event_source_remove(server->renderer_recovery.retry_timer);
        server->renderer_recovery.retry_timer = nullptr;
    }
}

int on_retry_timer(void *data) {
    auto *server = static_cast<BiomeServer *>(data);
    cancel_retry_timer(server);
    do_renderer_recreate(server);
    return 0;
}

void schedule_retry(BiomeServer *server) {
    BiomeRenderer &state = server->renderer_recovery;
    cancel_retry_timer(server);
    const int shift = std::min(state.retry_count, 5);
    const int delay_ms = std::min(kInitialRetryMs << shift, kMaxRetryMs);
    state.retry_count++;

    wl_event_loop *loop = wl_display_get_event_loop(server->display);
    state.retry_timer = wl_event_loop_add_timer(loop, on_retry_timer, server);
    if (state.retry_timer != nullptr) {
        wl_event_source_timer_update(state.retry_timer, delay_ms);
        wlr_log(WLR_INFO, "Retrying renderer recreation in %d ms (attempt %d)",
                delay_ms, state.retry_count);
    }
}

void do_renderer_recreate(BiomeServer *server) {
    BiomeRenderer &state = server->renderer_recovery;

    wlr_log(WLR_INFO, "Re-creating renderer after GPU reset");
    wlr_renderer *renderer = wlr_renderer_autocreate(server->backend);
    if (renderer == nullptr) {
        wlr_log(WLR_ERROR, "Unable to create renderer after GPU reset");
        schedule_retry(server);
        return;
    }

    wlr_allocator *allocator = wlr_allocator_autocreate(server->backend, renderer);
    if (allocator == nullptr) {
        wlr_log(WLR_ERROR, "Unable to create allocator after GPU reset");
        wlr_renderer_destroy(renderer);
        schedule_retry(server);
        return;
    }

    state.retry_count = 0;

    // Tear down scanout fades and per-output render timers before destroying
    // the old renderer/allocator.
    layer_shell_cancel_scanout_fades(server);
    output_reset_all_render_timers(server);

    wlr_renderer *old_renderer = server->renderer;
    wlr_allocator *old_allocator = server->allocator;
    server->renderer = renderer;
    server->allocator = allocator;

    wl_list_remove(&state.lost.link);
    wl_signal_add(&server->renderer->events.lost, &state.lost);

    wlr_compositor_set_renderer(server->compositor, server->renderer);

    BiomeOutput *output;
    wl_list_for_each(output, &server->outputs, link) {
        if (!wlr_output_init_render(output->wlr, server->allocator, server->renderer)) {
            wlr_log(WLR_ERROR, "output %s: failed to re-init render after GPU reset",
                    output->wlr->name);
        }
    }

    // Per-toplevel capture sources hold private wlr_outputs bound to the old
    // allocator/renderer; reset them before destroying the old ones.
    foreign_toplevel_reset_capture_sources(server);

    wlr_allocator_destroy(old_allocator);
    wlr_renderer_destroy(old_renderer);

    // wlr_scene releases CPU-backed buffers after texture upload, so
    // destroying old_renderer leaves compositor-owned scene buffers and
    // output cursors empty until re-uploaded.
    rerender_all_decorations(server);
    switcher_refresh(server);
    window_menu_close(server);
    snap_preview_hide(server);
    touch_identify_dismiss(server);
    cursor_reapply_xcursor(server);

    biome_log_flush_suppressed();

    wl_list_for_each(output, &server->outputs, link) {
        if (!output->disabled && !output->powered_off && output->wlr->enabled) {
            wlr_output_update_needs_frame(output->wlr);
            wlr_output_schedule_frame(output->wlr);
        }
    }
    wlr_log(WLR_INFO, "Renderer re-created after GPU reset");
}

void on_recreate_idle(void *data) {
    auto *server = static_cast<BiomeServer *>(data);
    server->renderer_recovery.recreate_idle = nullptr;
    do_renderer_recreate(server);
}

void handle_renderer_lost(wl_listener *listener, void *data) {
    (void)data;
    BiomeServer *server = biome_server_from(listener, BiomeRenderer, lost);
    BiomeRenderer &state = server->renderer_recovery;

    if (state.recreate_idle != nullptr || state.retry_timer != nullptr) {
        wlr_log(WLR_DEBUG, "Renderer re-creation already scheduled");
        return;
    }

    // Defer to idle: events.lost fires inside the old renderer's pass submission.
    wlr_log(WLR_INFO, "Scheduling renderer re-creation after GPU reset");
    state.recreate_idle = wl_event_loop_add_idle(
        wl_display_get_event_loop(server->display), on_recreate_idle, server);
}

} // namespace

void renderer_recovery_init(BiomeServer *server) {
    BiomeRenderer &state = server->renderer_recovery;
    state.server = server;
    state.lost.notify = handle_renderer_lost;
    wl_signal_add(&server->renderer->events.lost, &state.lost);
}

void renderer_recovery_finish(BiomeServer *server) {
    BiomeRenderer &state = server->renderer_recovery;
    if (state.recreate_idle != nullptr) {
        wl_event_source_remove(state.recreate_idle);
        state.recreate_idle = nullptr;
    }
    cancel_retry_timer(server);
    wl_list_remove(&state.lost.link);
}
