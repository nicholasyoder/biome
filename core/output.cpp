// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/output.h"
#include "core/output_color.h"

#include "core/cursor.h"
#include "core/gamma.h"
#include "core/layers.h"
#include "core/output_arrange.h"
#include "core/output_management.h"
#include "core/output_power.h"
#include "core/output_scale.h"
#include "core/pixel_crop.h"
#include "desktop/ext_workspace.h"
#include "desktop/idle.h"
#include "desktop/layer_shell.h"
#include "desktop/session_lock.h"
#include "desktop/toplevel.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <sys/timerfd.h>
#include <tuple>
#include <unistd.h>
#include <vector>

static void server_new_output(wl_listener *listener, void *data);
static void output_sync_geometry(BiomeOutput *output);

// A cursor left outside every output (e.g. its output was disabled or moved)
// would otherwise sit unreachable until the next motion event.
static void rescue_cursor(BiomeServer *server) {
    wlr_box layout_box = {};
    wlr_output_layout_get_box(server->output_layout, nullptr, &layout_box);
    if (wlr_box_empty(&layout_box) ||
        wlr_output_layout_output_at(server->output_layout, server->cursor->x, server->cursor->y) != nullptr) {
        return;
    }
    wlr_cursor_warp_closest(server->cursor, nullptr, server->cursor->x, server->cursor->y);
    cursor_rebase(server); // refresh pointer focus at the warped position
}

void output_layout_settled(BiomeServer *server) {
    snap_preview_hide(server); // its dwell output may be gone
    toplevels_relocate_for_layout(server);
    rescue_cursor(server);
}

static const OutputConfig *output_config_of(BiomeServer *server, BiomeOutput *output) {
    if (output->wlr->name == nullptr) {
        return nullptr;
    }
    auto it = server->output_configs.find(output->wlr->name);
    return it != server->output_configs.end() ? &it->second : nullptr;
}

void output_relayout(BiomeServer *server) {
    wlr_output_layout *layout = server->output_layout;

    std::vector<BiomeOutput *> placed;
    std::vector<RelayoutOutput> inputs;
    BiomeOutput *output;
    wl_list_for_each(output, &server->outputs, link) {
        wlr_output_layout_output *l_output = wlr_output_layout_get(layout, output->wlr);
        if (output->disabled || l_output == nullptr) {
            continue;
        }
        RelayoutOutput in;
        if (const OutputConfig *cfg = output_config_of(server, output); cfg && cfg->position) {
            in.has_position = true;
            std::tie(in.x, in.y) = *cfg->position;
            in.generation = cfg->position_generation;
        }
        in.auto_configured = l_output->auto_configured;
        in.cur_x = l_output->x;
        in.cur_y = l_output->y;
        placed.push_back(output);
        inputs.push_back(in);
    }

    // Back to the last live layout; positions predating the latest apply are auto-placed instead.
    std::vector<RelayoutStep> steps = plan_relayout(inputs);
    std::vector<BiomeOutput *> manual;
    for (size_t i = 0; i < placed.size(); ++i) {
        if (steps[i].action == RelayoutAction::AutoPlace) {
            wlr_log(WLR_INFO, "output %s: position predates the last layout change, auto-placing",
                    placed[i]->wlr->name);
            wlr_output_layout_add_auto(layout, placed[i]->wlr);
        } else if (steps[i].action == RelayoutAction::Place) {
            wlr_output_layout_add(layout, placed[i]->wlr, inputs[i].x, inputs[i].y);
        }
        if (steps[i].manual) {
            manual.push_back(placed[i]);
        }
    }
    // Auto-placed outputs are chained right of the rightmost manual one, so can't cause a gap.
    if (manual.size() < 2) {
        return;
    }

    // Top-left anchor, so the result doesn't depend on hotplug order.
    std::vector<wlr_box> boxes(manual.size());
    size_t anchor = 0;
    for (size_t i = 0; i < manual.size(); ++i) {
        wlr_output_layout_get_box(layout, manual[i]->wlr, &boxes[i]);
        if (boxes[i].x < boxes[anchor].x || (boxes[i].x == boxes[anchor].x && boxes[i].y < boxes[anchor].y)) {
            anchor = i;
        }
    }

    std::vector<wlr_box> arranged = boxes;
    bool ok = close_layout_gaps(arranged, anchor);
    std::vector<int> components = layout_components(arranged);
    for (size_t i = 0; i < manual.size(); ++i) {
        const char *name = manual[i]->wlr->name;
        if (!ok && components[i] != components[anchor]) {
            wlr_log(WLR_INFO, "output %s: can't close layout gap without overlap, auto-placing", name);
            wlr_output_layout_add_auto(layout, manual[i]->wlr);
        } else if (arranged[i].x != boxes[i].x || arranged[i].y != boxes[i].y) {
            wlr_log(WLR_INFO, "output %s: closed layout gap, moved to %d,%d", name, arranged[i].x, arranged[i].y);
            wlr_output_layout_add(layout, manual[i]->wlr, arranged[i].x, arranged[i].y);
        }
    }
}

// Shared epilogue for hardware-driven output changes. `restored` (new output) gets its
// homed windows back between the relayout and the settle.
static void output_layout_changed_by_hardware(BiomeServer *server, wlr_output *restored = nullptr) {
    output_relayout(server);
    if (restored != nullptr) {
        toplevels_home_restore(server, restored);
    }
    output_layout_settled(server);
    output_management_schedule_publish(server);
}

static void output_layout_changed(wl_listener *listener, void *data) {
    (void)data;
    BiomeServer *server = biome_server_from(listener, BiomeOutputEvents, layout_change);
    BiomeOutput *output;
    bool usable_changed = false;
    wl_list_for_each(output, &server->outputs, link) {
        wlr_box before = output->usable_area;
        output_sync_geometry(output);
        usable_changed |= !wlr_box_equal(&before, &output->usable_area);
    }
    // A scale/mode change outside an apply (e.g. DPMS wake) resizes usable_area with no settle after it.
    if (usable_changed) {
        toplevels_relocate_for_layout(server);
    }
    output_management_schedule_publish(server);
}

BiomeOutput *biome_output_from_wlr(BiomeServer *server, wlr_output *wlr_output) {
    BiomeOutput *candidate;
    wl_list_for_each(candidate, &server->outputs, link) {
        if (candidate->wlr == wlr_output) {
            return candidate;
        }
    }
    return nullptr;
}

void output_manager_init(BiomeServer *server) {
    server->output_events.server = server;
    server->output_layout = wlr_output_layout_create(server->display);

    wl_list_init(&server->outputs);
    server->output_configs = load_output_configs();
    server->output_events.new_output.notify = server_new_output;
    wl_signal_add(&server->backend->events.new_output, &server->output_events.new_output);

    // Handles all rendering and damage tracking; things get added to it at
    // the proper positions and wlr_scene_output_commit() renders a frame.
    server->scene = wlr_scene_create();
    if (server->linux_dmabuf != nullptr) {
        wlr_scene_set_linux_dmabuf_v1(server->scene, server->linux_dmabuf);
    }
    server->scene_layout = wlr_scene_attach_output_layout(server->scene, server->output_layout);
    server->output_events.layout_change.notify = output_layout_changed;
    wl_signal_add(&server->output_layout->events.change, &server->output_events.layout_change);
    scene_layers_init(server);
    output_management_init(server);

    // Self-contained: listens to output_layout's own add/change/destroy
    // signals itself, so nothing else needs to touch the returned pointer
    // after creation (same one-call shape as
    // wlr_primary_selection_v1_device_manager_create in core/main.cpp).
    wlr_xdg_output_manager_v1_create(server->display, server->output_layout);
}

void output_manager_finish(BiomeServer *server) {
    wl_list_remove(&server->output_events.new_output.link);
    wl_list_remove(&server->output_events.layout_change.link);
    output_management_finish(server);
}

// Diagnostic only - logs how often output_frame fires vs. how often it
// actually rendered a new buffer (wlr_scene_output_commit() returns false
// when there's no damage, meaning the frame event fired but nothing was
// redrawn). A high fire count with a low render count would mean something
// is calling wlr_output_schedule_frame() more than it needs to; a high
// render count would mean real damage is churning. Logged every ~10s at
// WLR_DEBUG (default only in dev builds; see BIOME_DEBUG).
namespace {
uint64_t g_frame_fires_since_log = 0;
uint64_t g_frame_renders_since_log = 0;
uint64_t g_frame_late_latched_since_log = 0;
timespec g_frame_last_log{};

int64_t monotonic_now_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return timespec_to_ns(ts);
}
} // namespace

static void output_finish_scene_timer(BiomeOutput *output) {
    wlr_scene_timer_finish(&output->scene_timer);
    output->scene_timer = {};
    output->scene_timer_valid = false;
}

static void output_disarm_frame_timer(BiomeOutput *output) {
    if (output->frame_timer_armed && output->frame_timer_fd >= 0) {
        itimerspec zero = {};
        timerfd_settime(output->frame_timer_fd, 0, &zero, nullptr);
    }
    output->frame_timer_armed = false;
}

static bool output_arm_frame_timer(BiomeOutput *output, const FramePlan &plan) {
    if (output->frame_timer_fd < 0 || output->frame_timer_source == nullptr) {
        return false;
    }
    itimerspec its = {};
    its.it_value = ns_to_timespec(plan.wake_time_ns);
    if (timerfd_settime(output->frame_timer_fd, TFD_TIMER_ABSTIME, &its, nullptr) != 0) {
        wlr_log_errno(WLR_ERROR, "output %s: timerfd_settime failed", output->wlr->name);
        return false;
    }
    output->frame_timer_armed = true;
    output->planned_commit_deadline_ns = plan.commit_deadline_ns;
    output->planned_present_ns = plan.predicted_present_ns;
    return true;
}

void output_reset_frame_pacing(BiomeOutput *output) {
    output_disarm_frame_timer(output);
    output_finish_scene_timer(output);
    frame_clock_reset(&output->frame_clock, refresh_ns_from_mhz(output->wlr->refresh));
}

void output_reset_all_render_timers(BiomeServer *server) {
    BiomeOutput *output;
    wl_list_for_each(output, &server->outputs, link) {
        output_disarm_frame_timer(output);
        output_finish_scene_timer(output);
    }
}

static bool toplevel_is_visible_fullscreen_on(BiomeToplevel *t, BiomeOutput *output) {
    BiomeServer *server = output->server;
    return !server->session_locked && toplevel_surface(t) != nullptr && t->fullscreen &&
        !t->reposition_pending && t->scene_tree->node.enabled &&
        t->scene_tree->node.parent == server->layers.fullscreen &&
        toplevel_content_output(t) == output->wlr;
}

static bool output_has_visible_fullscreen(BiomeOutput *output) {
    BiomeServer *server = output->server;
    if (server->session_locked) {
        return false;
    }
    BiomeToplevel *t;
    wl_list_for_each(t, &server->toplevels, link) {
        if (toplevel_is_visible_fullscreen_on(t, output)) {
            return true;
        }
    }
    return false;
}

// True if a visible fullscreen window on this output asked for async presentation.
static bool output_wants_tearing(BiomeOutput *output) {
    BiomeServer *server = output->server;
    if (server->session_locked) {
        return false;
    }
    BiomeToplevel *t;
    wl_list_for_each(t, &server->toplevels, link) {
        if (toplevel_is_visible_fullscreen_on(t, output) &&
            wlr_tearing_control_manager_v1_surface_hint_from_surface(
                server->output_events.tearing, toplevel_surface(t)) ==
                WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC) {
            return true;
        }
    }
    return false;
}

static bool output_wants_adaptive_sync(BiomeOutput *output) {
    return output->adaptive_sync_requested || output_has_visible_fullscreen(output);
}

static bool output_can_change_adaptive_sync(BiomeOutput *output, bool want_vrr) {
    if (!output->wlr->adaptive_sync_supported) {
        return false;
    }
    const bool current_vrr =
        output->wlr->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    if (want_vrr == current_vrr) {
        return false;
    }
    return !want_vrr || !output->adaptive_sync_failed;
}

// Builds and commits the scene only when wlr_scene_output_needs_frame() is true,
// avoiding bufferless DRM commits that stall mixed-refresh multi-monitor setups.
static bool output_commit_scene(BiomeOutput *output, wlr_scene_output *scene_output,
                                bool want_vrr, bool want_tearing, bool *tearing_used) {
    *tearing_used = false;
    if (!wlr_scene_output_needs_frame(scene_output)) {
        return false;
    }
    wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_scene_output_state_options options = {};
    options.timer = &output->scene_timer;
    output->scene_timer_valid = false;
    // The scene only sets up its SDR->PQ transform when build_state sees the
    // description, and not if that frame is direct scanout.
    const bool apply_hdr = output->hdr && !output->hdr_applied;
    if (apply_hdr) {
        output->hdr = output_state_set_hdr(output->wlr, &state);
        wlr_output_lock_attach_render(output->wlr, true);
    }
    bool committed;
    {
        PixelExactCrop crop(scene_output);
        committed = wlr_scene_output_build_state(scene_output, &state, &options);
    }
    if (apply_hdr) {
        wlr_output_lock_attach_render(output->wlr, false);
    }
    if (committed) {
        // Test VRR before tearing: DRM rejects async page-flips on the same
        // commit as a CRTC property change, so tearing yields on the transition frame.
        if (output_can_change_adaptive_sync(output, want_vrr)) {
            wlr_output_state_set_adaptive_sync_enabled(&state, want_vrr);
            if (!wlr_output_test_state(output->wlr, &state)) {
                state.committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
                state.adaptive_sync_enabled = false;
                if (want_vrr) {
                    output->adaptive_sync_failed = true;
                    wlr_log(WLR_INFO, "output %s: adaptive sync rejected, caching as unsupported",
                            output->wlr->name);
                }
            }
        }
        if (want_tearing) {
            state.tearing_page_flip = true;
            if (!wlr_output_test_state(output->wlr, &state)) {
                state.tearing_page_flip = false;
            }
        }
        *tearing_used = state.tearing_page_flip;
        committed = wlr_output_commit_state(output->wlr, &state);
        output->scene_timer_valid = committed;
    }
    if (committed && apply_hdr) {
        output->hdr_applied = true;
    }
    if (!committed) {
        output_finish_scene_timer(output);
    }
    wlr_output_state_finish(&state);
    return committed;
}

static void output_commit_frame(BiomeOutput *output, bool used_late_latch,
                                int64_t commit_deadline_ns, int64_t predicted_present_ns) {
    BiomeServer *server = output->server;
    wlr_scene_output *scene_output = wlr_scene_get_scene_output(server->scene, output->wlr);
    if (scene_output == nullptr || output->disabled || output->powered_off || !output->wlr->enabled) {
        return;
    }

    const int64_t commit_start_ns = monotonic_now_ns();
    // Collect any deferred scene timer (backends without HW_COMPLETION, e.g.
    // headless, fire events.present before the GPU finishes the render pass).
    if (output->scene_timer_valid) {
        const int64_t deferred_ns = wlr_scene_timer_get_duration_ns(&output->scene_timer);
        if (deferred_ns >= 0) {
            frame_clock_record_cost(&output->frame_clock, commit_start_ns, deferred_ns);
        }
        output_finish_scene_timer(output);
    }

    const timespec sample_ts = ns_to_timespec(
        predicted_present_ns > 0 ? predicted_present_ns : commit_start_ns);
    const bool still_fading = update_layer_surface_fades(output, &sample_ts);
    idle_update_inhibited(server);

    const bool was_vrr = output->wlr->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    const bool want_vrr = output_wants_adaptive_sync(output);
    const bool want_tearing = output_wants_tearing(output);
    bool tearing_used = false;
    const bool rendered = output_commit_scene(output, scene_output, want_vrr, want_tearing, &tearing_used);
    const bool is_vrr = output->wlr->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    if (was_vrr != is_vrr) {
        wlr_log(WLR_DEBUG, "output %s: adaptive sync %s", output->wlr->name,
                is_vrr ? "enabled" : "disabled");
    }

    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const int64_t commit_end_ns = timespec_to_ns(now);
    if (rendered) {
        frame_clock_on_commit(&output->frame_clock, output->wlr->commit_seq,
                              commit_start_ns, commit_end_ns,
                              commit_deadline_ns, predicted_present_ns,
                              used_late_latch, tearing_used || was_vrr || is_vrr);
    }

    wlr_scene_output_send_frame_done(scene_output, &now);

    g_frame_fires_since_log++;
    if (rendered) {
        g_frame_renders_since_log++;
    }
    if (used_late_latch) {
        g_frame_late_latched_since_log++;
    }
    if (now.tv_sec - g_frame_last_log.tv_sec >= 10) {
        wlr_log(WLR_DEBUG,
                "output-frame: %llu fires, %llu rendered, %llu late-latched, over last ~10s",
                static_cast<unsigned long long>(g_frame_fires_since_log),
                static_cast<unsigned long long>(g_frame_renders_since_log),
                static_cast<unsigned long long>(g_frame_late_latched_since_log));
        g_frame_fires_since_log = 0;
        g_frame_renders_since_log = 0;
        g_frame_late_latched_since_log = 0;
        g_frame_last_log = now;
    }

    // Biome's rendering is damage-driven, so active fades keep the loop alive.
    if (still_fading) {
        wlr_output_schedule_frame(output->wlr);
    }

    // ext-session-lock-v1: wait for every enabled output to commit a locked frame
    // before sending `locked`.
    if (server->session_locked && output->pending_lock_frame) {
        output->pending_lock_frame = false;
        session_lock_maybe_send_locked(server);
    }
}

static int handle_frame_timer(int fd, uint32_t mask, void *data) {
    (void)mask;
    auto *output = static_cast<BiomeOutput *>(data);
    uint64_t expirations = 0;
    while (read(fd, &expirations, sizeof(expirations)) > 0) {
    }
    if (!output->frame_timer_armed) {
        return 0;
    }
    output->frame_timer_armed = false;
    output_commit_frame(output, /*used_late_latch=*/true,
                        output->planned_commit_deadline_ns, output->planned_present_ns);
    return 0;
}

static void output_present(wl_listener *listener, void *data) {
    BiomeOutput *output = wl_container_of(listener, output, present);
    auto *event = static_cast<const wlr_output_event_present *>(data);

    int64_t scene_duration_ns = -1;
    if (output->scene_timer_valid &&
        (event->flags & WLR_OUTPUT_PRESENT_HW_COMPLETION) != 0 &&
        output->frame_clock.has_pending_commit &&
        event->commit_seq == output->frame_clock.pending_commit_seq) {
        scene_duration_ns = wlr_scene_timer_get_duration_ns(&output->scene_timer);
        output_finish_scene_timer(output);
    }

    const int64_t refresh_ns = event->refresh > 0
        ? static_cast<int64_t>(event->refresh)
        : refresh_ns_from_mhz(output->wlr->refresh);
    const bool vrr_active =
        output->wlr->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    frame_clock_on_present(&output->frame_clock, event->commit_seq, event->presented,
                           timespec_to_ns(event->when), refresh_ns,
                           scene_duration_ns, vrr_active);
}

// Called when this output is ready for a frame; arms the per-output late-latch
// timerfd unless bypassed (tearing, VRR, lock frame, or unanchored clock).
static void output_frame(wl_listener *listener, void *data) {
    (void)data;
    BiomeOutput *output = wl_container_of(listener, output, frame);
    BiomeServer *server = output->server;
    wlr_scene_output *scene_output = wlr_scene_get_scene_output(server->scene, output->wlr);
    if (scene_output == nullptr || output->disabled || output->powered_off || !output->wlr->enabled) {
        output_disarm_frame_timer(output);
        return;
    }

    if (output->wlr->refresh > 0) {
        frame_clock_set_refresh(&output->frame_clock, refresh_ns_from_mhz(output->wlr->refresh));
    }

    const bool lock_frame_needed = server->session_locked && output->pending_lock_frame;
    const bool fades_active = layer_shell_has_active_fades(output);
    if (!wlr_scene_output_needs_frame(scene_output) && !fades_active && !lock_frame_needed) {
        output_disarm_frame_timer(output);
        return;
    }

    const bool vrr_active = output->wlr->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    const bool want_vrr = output_wants_adaptive_sync(output);
    const bool vrr_enabling = want_vrr && output_can_change_adaptive_sync(output, true);
    const bool want_tearing = output_wants_tearing(output);
    const bool bypass = want_tearing || vrr_active || vrr_enabling || lock_frame_needed;

    if (output->frame_timer_armed) {
        if (!bypass) {
            return; // Already armed for this vblank; coalesce intermediate damage.
        }
        output_disarm_frame_timer(output);
    }

    const int64_t now_ns = monotonic_now_ns();
    const FramePlan plan = frame_clock_plan(&output->frame_clock, now_ns, bypass);
    if (plan.should_delay && output_arm_frame_timer(output, plan)) {
        return;
    }

    output_commit_frame(output, /*used_late_latch=*/false,
                        plan.commit_deadline_ns, plan.predicted_present_ns);
}

// e.g. Wayland/X11 backends request a new mode when the output window resizes.
static void output_request_state(wl_listener *listener, void *data) {
    BiomeOutput *output = wl_container_of(listener, output, request_state);
    auto *event = static_cast<const wlr_output_event_request_state *>(data);
    wlr_output_commit_state(output->wlr, event->state);
    output->adaptive_sync_failed = false;

    output_sync_geometry(output);
    output_layout_changed_by_hardware(output->server);
}

static void output_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeOutput *output = wl_container_of(listener, output, destroy);

    output_power_handle_output_destroy(output);
    toplevels_home_begin(output->server, output->wlr);

    // Leaves the layout now (rather than in the layout's own destroy
    // listener, which runs after this one) so the settle below sees it gone.
    output_set_enabled(output, false);

    // Otherwise they leak at (0,0), and the opaque lock_rect covers whatever output sits
    // there while locked. The layer trees are empty by now (surfaces destroyed above).
    wlr_scene_node_destroy(&output->layer_background->node);
    wlr_scene_node_destroy(&output->layer_bottom->node);
    wlr_scene_node_destroy(&output->layer_top->node);
    wlr_scene_node_destroy(&output->layer_overlay->node);
    wlr_scene_node_destroy(&output->lock_tree->node);

    wl_list_remove(&output->frame.link);
    wl_list_remove(&output->present.link);
    wl_list_remove(&output->request_state.link);
    wl_list_remove(&output->destroy.link);
    wl_list_remove(&output->link);
    output_disarm_frame_timer(output);
    output_finish_scene_timer(output);
    if (output->frame_timer_source != nullptr) {
        wl_event_source_remove(output->frame_timer_source);
        output->frame_timer_source = nullptr;
    }
    if (output->frame_timer_fd >= 0) {
        close(output->frame_timer_fd);
        output->frame_timer_fd = -1;
    }
    BiomeServer *server = output->server;
    free(output);
    output_layout_changed_by_hardware(server);
    toplevels_home_end(server);
}

// The single place output-position-dependent state is updated; idempotent.
static void output_sync_geometry(BiomeOutput *output) {
    wlr_output_layout_output *l_output = wlr_output_layout_get(output->server->output_layout, output->wlr);
    if (l_output != nullptr) {
        output->layout_x = l_output->x;
        output->layout_y = l_output->y;
    }
    // Out of the layout, hide rather than park at 0,0: the opaque lock_rect would cover another
    // output's lock surface there.
    wlr_scene_tree *trees[] = {output->layer_background, output->layer_bottom, output->layer_top,
                               output->layer_overlay, output->lock_tree};
    for (wlr_scene_tree *tree : trees) {
        wlr_scene_node_set_enabled(&tree->node, l_output != nullptr);
        wlr_scene_node_set_position(&tree->node, output->layout_x, output->layout_y);
    }

    // A stale-sized blank rect would expose desktop content around its edges
    // while locked.
    int width, height;
    wlr_output_effective_resolution(output->wlr, &width, &height);
    if (output->lock_rect->width != width || output->lock_rect->height != height) {
        wlr_scene_rect_set_size(output->lock_rect, width, height);
        if (output->lock_surface != nullptr) {
            wlr_session_lock_surface_v1_configure(output->lock_surface, static_cast<uint32_t>(width),
                                                   static_cast<uint32_t>(height));
        }
    }

    arrange_layers(output);
}

void output_set_enabled(BiomeOutput *output, bool enabled, std::optional<std::pair<int, int>> position) {
    BiomeServer *server = output->server;
    if (enabled) {
        wlr_output_layout_output *l_output =
            position.has_value()
                ? wlr_output_layout_add(server->output_layout, output->wlr, position->first, position->second)
                : wlr_output_layout_add_auto(server->output_layout, output->wlr);
        // Disabling destroys the scene output, so an existing one is already
        // wired to the layout (re-adding it asserts).
        if (wlr_scene_get_scene_output(server->scene, output->wlr) == nullptr) {
            wlr_scene_output *scene_output = wlr_scene_output_create(server->scene, output->wlr);
            wlr_scene_output_layout_add_output(server->scene_layout, l_output, scene_output);
            gamma_reapply(server, output->wlr);
            output->hdr_applied = false; // a new scene output has no transform yet
        }
        output->disabled = false;
        output->adaptive_sync_failed = false;
    } else {
        output_reset_frame_pacing(output);
        // Scene output and layout entry go first, so nothing below (layer close, relocation,
        // hiding the lock rect) can enter a surface into an output mid-destroy (wlroots asserts).
        if (wlr_scene_output *scene_output = wlr_scene_get_scene_output(server->scene, output->wlr)) {
            wlr_scene_output_destroy(scene_output);
        }
        wlr_output_layout_remove(server->output_layout, output->wlr);
        layer_shell_close_output_surfaces(output);
        output->disabled = true;
        // A disabled output will never present the locked frame it's waiting on.
        output->pending_lock_frame = false;
        session_lock_maybe_send_locked(server);
    }
    output_sync_geometry(output);
}

// Searches wlr_output's advertised mode list for the best match to a
// configured width/height/refresh (refresh_mhz == 0 means "any refresh").
// Prefers an exact refresh match, then the driver's own preferred mode
// among same-size matches, then any same-size match. Returns nullptr if no
// mode of that size is advertised at all (e.g. the nested Wayland/X11 dev
// backends, which have no fixed mode list).
static wlr_output_mode *find_matching_mode(wlr_output *wlr_output, const OutputConfig::Mode &wanted) {
    wlr_output_mode *any_size_match = nullptr;
    wlr_output_mode *preferred_size_match = nullptr;
    wlr_output_mode *mode_iter;
    wl_list_for_each(mode_iter, &wlr_output->modes, link) {
        if (mode_iter->width != wanted.width || mode_iter->height != wanted.height) {
            continue;
        }
        if (wanted.refresh_mhz != 0 && mode_iter->refresh == wanted.refresh_mhz) {
            return mode_iter;
        }
        if (any_size_match == nullptr) {
            any_size_match = mode_iter;
        }
        if (mode_iter->preferred) {
            preferred_size_match = mode_iter;
        }
    }
    return preferred_size_match != nullptr ? preferred_size_match : any_size_match;
}

// Highest refresh at the preferred resolution; the preferred mode is often just 60 Hz.
static wlr_output_mode *default_mode(wlr_output *wlr_output) {
    wlr_output_mode *best = wlr_output_preferred_mode(wlr_output);
    if (best == nullptr) {
        return nullptr;
    }
    wlr_output_mode *mode;
    wl_list_for_each(mode, &wlr_output->modes, link) {
        if (mode->width == best->width && mode->height == best->height && mode->refresh > best->refresh) {
            best = mode;
        }
    }
    return best;
}

static bool commit_initial_state(wlr_output *wlr_output, wlr_output_state *state,
                                 bool want_vrr, bool *vrr_enabled, bool *vrr_failed) {
    *vrr_enabled = false;
    *vrr_failed = false;
    if (want_vrr && wlr_output->adaptive_sync_supported) {
        wlr_output_state_set_adaptive_sync_enabled(state, true);
        if (wlr_output_commit_state(wlr_output, state)) {
            *vrr_enabled = true;
            return true;
        }
        // Retry the same mode without VRR before blaming the mode.
        state->committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
        state->adaptive_sync_enabled = false;
        if (wlr_output_commit_state(wlr_output, state)) {
            wlr_log(WLR_INFO, "output %s: configured adaptive_sync rejected for mode, disabling",
                    wlr_output->name);
            *vrr_failed = true;
            return true;
        }
        return false;
    }
    return wlr_output_commit_state(wlr_output, state);
}

static void server_new_output(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeOutputEvents, new_output);
    auto *wlr_output = static_cast<struct wlr_output *>(data);

    wlr_output_init_render(wlr_output, server->allocator, server->renderer);

    OutputConfig cfg; // documented defaults if this connector has no config entry
    if (wlr_output->name != nullptr) {
        auto it = server->output_configs.find(wlr_output->name);
        if (it != server->output_configs.end()) {
            cfg = it->second;
        }
    }
    wlr_output_state state;
    wlr_output_state_init(&state);

    // Always bring the output up enabled on this first commit, even one
    // configured enabled=false - committing enabled=false as a connector's
    // very first-ever state (mode included or not) crashes the backend on
    // real DRM/KMS. A config-disabled output gets blanked below instead.
    wlr_output_state_set_enabled(&state, true);

    // A rejected modeset retries with the preferred mode, unless that's what was just tried.
    bool can_retry = cfg.mode.has_value();
    int mode_width = wlr_output->width;
    int mode_height = wlr_output->height;
    if (cfg.mode.has_value()) {
        wlr_output_mode *chosen_mode = find_matching_mode(wlr_output, *cfg.mode);
        if (chosen_mode != nullptr) {
            wlr_output_state_set_mode(&state, chosen_mode);
            mode_width = chosen_mode->width;
            mode_height = chosen_mode->height;
        } else {
            // No advertised mode matches - either this backend has no
            // fixed mode list at all (the nested Wayland/X11 dev
            // backends) or this exact size isn't offered. Custom modes
            // "may result in visual artifacts" on real DRM/KMS per
            // wlr_output_state_set_custom_mode()'s own doc comment, but
            // are the only way to honor an exact user-requested
            // resolution the driver doesn't enumerate.
            wlr_log(WLR_ERROR,
                    "output %s: no matching mode for configured %dx%d@%d, using custom mode",
                    wlr_output->name, cfg.mode->width, cfg.mode->height, cfg.mode->refresh_mhz);
            wlr_output_state_set_custom_mode(&state, cfg.mode->width, cfg.mode->height,
                                              cfg.mode->refresh_mhz);
            mode_width = cfg.mode->width;
            mode_height = cfg.mode->height;
        }
    } else {
        // Some backends (e.g. DRM+KMS) require a mode to be set before use.
        wlr_output_mode *mode = default_mode(wlr_output);
        if (mode != nullptr) {
            wlr_output_state_set_mode(&state, mode);
            mode_width = mode->width;
            mode_height = mode->height;
            can_retry = mode != wlr_output_preferred_mode(wlr_output);
        }
    }

    const double scale = cfg.scale.value_or(
        default_output_scale(wlr_output->name, mode_width, mode_height,
                             wlr_output->phys_width, wlr_output->phys_height));
    wlr_log(WLR_INFO, "output %s connected: enabled=%d scale=%s%.2f adaptive_sync=%d pos=%s%d,%d",
            wlr_output->name, cfg.enabled, cfg.scale ? "" : "auto ", scale, cfg.adaptive_sync,
            cfg.position ? "" : "auto ", cfg.position ? cfg.position->first : 0,
            cfg.position ? cfg.position->second : 0);
    if (cfg.adaptive_sync && !wlr_output->adaptive_sync_supported) {
        wlr_log(WLR_INFO, "output %s: configured adaptive_sync not supported by output",
                wlr_output->name);
    }

    wlr_output_state_set_scale(&state, static_cast<float>(scale));
    wlr_output_state_set_transform(&state, cfg.transform);

    bool vrr_enabled = false;
    bool vrr_failed = false;
    bool modeset_ok = commit_initial_state(wlr_output, &state, cfg.adaptive_sync, &vrr_enabled, &vrr_failed);
    wlr_output_state_finish(&state);
    if (!modeset_ok && can_retry) {
        wlr_log(WLR_ERROR, "output %s: modeset failed, retrying with preferred mode", wlr_output->name);
        wlr_output_state retry;
        wlr_output_state_init(&retry);
        wlr_output_state_set_enabled(&retry, true);
        int retry_width = wlr_output->width;
        int retry_height = wlr_output->height;
        if (wlr_output_mode *mode = wlr_output_preferred_mode(wlr_output)) {
            wlr_output_state_set_mode(&retry, mode);
            retry_width = mode->width;
            retry_height = mode->height;
        }
        const double retry_scale = cfg.scale.value_or(
            default_output_scale(wlr_output->name, retry_width, retry_height,
                                 wlr_output->phys_width, wlr_output->phys_height));
        wlr_output_state_set_scale(&retry, static_cast<float>(retry_scale));
        wlr_output_state_set_transform(&retry, cfg.transform);
        modeset_ok = commit_initial_state(wlr_output, &retry, cfg.adaptive_sync, &vrr_enabled, &vrr_failed);
        wlr_output_state_finish(&retry);
    }
    if (modeset_ok) {
        output_apply_rgb_range(server, wlr_output, cfg.rgb_range);
    } else {
        wlr_log(WLR_ERROR, "output %s: modeset failed, leaving it disabled", wlr_output->name);
    }

    // Second commit to blank: configured off, or an HPD bounce on power-off
    // (some DP monitors/docks do this) that must not re-light the screen.
    bool reconnected_off = output_power_reconnected_off(server, wlr_output->name) && cfg.enabled;
    if (modeset_ok && (!cfg.enabled || reconnected_off)) {
        wlr_output_state blank_state;
        wlr_output_state_init(&blank_state);
        wlr_output_state_set_enabled(&blank_state, false);
        wlr_output_commit_state(wlr_output, &blank_state);
        wlr_output_state_finish(&blank_state);
    }

    auto *output = static_cast<BiomeOutput *>(calloc(1, sizeof(BiomeOutput)));
    output->wlr = wlr_output;
    output->server = server;
    output->frame_timer_fd = -1;
    frame_clock_init(&output->frame_clock, refresh_ns_from_mhz(wlr_output->refresh));

    output->frame_timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (output->frame_timer_fd >= 0) {
        output->frame_timer_source = wl_event_loop_add_fd(
            wl_display_get_event_loop(server->display),
            output->frame_timer_fd, WL_EVENT_READABLE, handle_frame_timer, output);
        if (output->frame_timer_source == nullptr) {
            close(output->frame_timer_fd);
            output->frame_timer_fd = -1;
        }
    }

    output->frame.notify = output_frame;
    wl_signal_add(&wlr_output->events.frame, &output->frame);
    output->present.notify = output_present;
    wl_signal_add(&wlr_output->events.present, &output->present);
    output->request_state.notify = output_request_state;
    wl_signal_add(&wlr_output->events.request_state, &output->request_state);
    output->destroy.notify = output_destroy;
    wl_signal_add(&wlr_output->events.destroy, &output->destroy);

    wl_list_insert(&server->outputs, &output->link);
    ext_workspace_output_enter(server, wlr_output);

    // wlr-layer-shell: one child tree per output-scoped layer, positioned at
    // this output's layout coords by output_sync_geometry().
    output->layer_background = wlr_scene_tree_create(server->layers.background);
    output->layer_bottom = wlr_scene_tree_create(server->layers.bottom);
    output->layer_top = wlr_scene_tree_create(server->layers.top);
    output->layer_overlay = wlr_scene_tree_create(server->layers.overlay);

    // ext-session-lock-v1: created for every output, locked or not, so a
    // monitor that appears while locked is blanked from its first frame.
    // lock_rect is the opaque fallback under any client lock surface.
    output->lock_tree = wlr_scene_tree_create(server->layers.session_lock);
    int lock_width, lock_height;
    wlr_output_effective_resolution(wlr_output, &lock_width, &lock_height);
    output->lock_rect =
        wlr_scene_rect_create(output->lock_tree, lock_width, lock_height,
            server->lock.abandoned ? kSessionLockAbandonedColor : kSessionLockColor);

    // A disabled output stays out of output_layout entirely: it has a
    // current_mode, so layout membership would give it real hit-testable space
    // that toplevel placement (desktop/toplevel.cpp) could target.
    output->disabled = !cfg.enabled || !modeset_ok;
    output->powered_off = reconnected_off;
    output->adaptive_sync_requested = vrr_enabled;
    output->hdr = cfg.hdr && output_supports_hdr(server, wlr_output);
    if (cfg.hdr && !output->hdr) {
        wlr_log(WLR_INFO, "output %s: configured hdr not supported by output or renderer",
                wlr_output->name);
    }
    output_set_enabled(output, cfg.enabled && modeset_ok, cfg.position);
    output->adaptive_sync_failed = vrr_failed;
    // Can move already-present outputs (restoring the last live layout), hence the settle.
    output_layout_changed_by_hardware(server, output->disabled ? nullptr : wlr_output);
}
