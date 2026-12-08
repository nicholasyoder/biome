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
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <xf86drm.h>

namespace {

constexpr int kInitialRetryMs = 250;
constexpr int kMaxRetryMs = 5000;

#if WLR_HAS_VULKAN_RENDERER
int open_first_drm_render_node() {
    int count = drmGetDevices2(0, nullptr, 0);
    if (count <= 0) {
        return -1;
    }
    auto **devices = static_cast<drmDevice **>(calloc(static_cast<size_t>(count), sizeof(drmDevice *)));
    if (devices == nullptr) {
        return -1;
    }
    count = drmGetDevices2(0, devices, count);
    int fd = -1;
    for (int i = 0; i < count; ++i) {
        if ((devices[i]->available_nodes & (1 << DRM_NODE_RENDER)) != 0) {
            const char *name = devices[i]->nodes[DRM_NODE_RENDER];
            wlr_log(WLR_DEBUG, "Opening DRM render node '%s' for Vulkan", name);
            fd = open(name, O_RDWR | O_CLOEXEC);
            if (fd < 0) {
                wlr_log_errno(WLR_DEBUG, "Failed to open '%s'", name);
            }
            break;
        }
    }
    for (int i = 0; i < count; ++i) {
        drmFreeDevice(&devices[i]);
    }
    free(devices);
    return fd;
}

// Mirrors wlroots' open_preferred_drm_fd() order for hardware Vulkan selection.
bool resolve_vulkan_drm_fd(wlr_backend *backend, int *drm_fd_out, bool *own_fd_out) {
    *drm_fd_out = -1;
    *own_fd_out = false;

    const char *render_name = getenv("WLR_RENDER_DRM_DEVICE");
    if (render_name != nullptr && render_name[0] != '\0') {
        wlr_log(WLR_INFO, "Opening DRM render node '%s' from WLR_RENDER_DRM_DEVICE", render_name);
        int fd = open(render_name, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            wlr_log_errno(WLR_ERROR, "Failed to open '%s'", render_name);
            return false;
        }
        if (drmGetNodeTypeFromFd(fd) != DRM_NODE_RENDER) {
            wlr_log(WLR_ERROR, "'%s' is not a DRM render node", render_name);
            close(fd);
            return false;
        }
        *drm_fd_out = fd;
        *own_fd_out = true;
        return true;
    }

    const int backend_drm_fd = wlr_backend_get_drm_fd(backend);
    if (backend_drm_fd >= 0) {
        *drm_fd_out = backend_drm_fd;
        return true;
    }

    if ((backend->buffer_caps & WLR_BUFFER_CAP_DMABUF) != 0) {
        int fd = open_first_drm_render_node();
        if (fd >= 0) {
            *drm_fd_out = fd;
            *own_fd_out = true;
            return true;
        }
    }

    return false;
}
#endif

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
    wlr_renderer *renderer = nullptr;
    wlr_allocator *allocator = nullptr;
    if (!renderer_create(server->backend, &renderer, &allocator)) {
        wlr_log(WLR_ERROR, "Unable to create renderer/allocator after GPU reset");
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

bool renderer_should_try_vulkan(const char *wlr_renderer_env, const char *force_software_env) {
    if (wlr_renderer_env != nullptr && wlr_renderer_env[0] != '\0') {
        return false;
    }
    if (force_software_env != nullptr && strcmp(force_software_env, "1") == 0) {
        return false;
    }
    return true;
}

bool renderer_create(wlr_backend *backend, wlr_renderer **out_renderer, wlr_allocator **out_allocator) {
    *out_renderer = nullptr;
    *out_allocator = nullptr;

#if WLR_HAS_VULKAN_RENDERER
    if (renderer_should_try_vulkan(getenv("WLR_RENDERER"), getenv("WLR_RENDERER_FORCE_SOFTWARE"))) {
        int drm_fd = -1;
        bool own_drm_fd = false;
        if (resolve_vulkan_drm_fd(backend, &drm_fd, &own_drm_fd)) {
            wlr_renderer *vk_renderer = wlr_vk_renderer_create_with_drm_fd(drm_fd);
            if (own_drm_fd) {
                close(drm_fd);
            }
            if (vk_renderer != nullptr) {
                const char *no_explicit_sync = getenv("WLR_RENDER_NO_EXPLICIT_SYNC");
                if (no_explicit_sync != nullptr && strcmp(no_explicit_sync, "1") == 0) {
                    vk_renderer->features.timeline = false;
                }
                wlr_allocator *vk_allocator = wlr_allocator_autocreate(backend, vk_renderer);
                if (vk_allocator != nullptr) {
                    wlr_log(WLR_INFO, "Using wlroots Vulkan renderer");
                    *out_renderer = vk_renderer;
                    *out_allocator = vk_allocator;
                    return true;
                }
                wlr_log(WLR_INFO, "Allocator creation failed for Vulkan renderer; falling back to wlr_renderer_autocreate()");
                wlr_renderer_destroy(vk_renderer);
            } else {
                wlr_log(WLR_INFO, "Vulkan renderer unavailable; falling back to wlr_renderer_autocreate()");
            }
        } else {
            wlr_log(WLR_DEBUG, "No DRM render device available for Vulkan; falling back to wlr_renderer_autocreate()");
        }
    }
#endif

    wlr_renderer *renderer = wlr_renderer_autocreate(backend);
    if (renderer == nullptr) {
        return false;
    }
    wlr_allocator *allocator = wlr_allocator_autocreate(backend, renderer);
    if (allocator == nullptr) {
        wlr_renderer_destroy(renderer);
        return false;
    }
#if WLR_HAS_VULKAN_RENDERER
    if (wlr_renderer_is_vk(renderer)) {
        wlr_log(WLR_INFO, "Using wlroots Vulkan renderer");
    }
#endif
    *out_renderer = renderer;
    *out_allocator = allocator;
    return true;
}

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
