// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/commit_fence.h"

#include <drm.h>

#include <cstdlib>

namespace {

// Caps eventfd usage if a misbehaving client pipelines unsignaled commits without
// waiting for frame callbacks; further commits still queue behind locked ones.
constexpr int kMaxPendingWaitsPerSurface = 32;

struct TrackedSurface;

struct PendingFenceWait {
    wl_list link = {}; // TrackedSurface::pending_waits
    TrackedSurface *tracked = nullptr;
    wlr_drm_syncobj_timeline_waiter waiter = {};
    uint32_t cached_seq = 0;
};

struct TrackedSurface {
    wl_list link = {}; // BiomeCommitFence::tracked_surfaces
    wl_event_loop *loop = nullptr;
    wlr_surface *surface = nullptr;
    wl_listener client_commit = {};
    wl_listener commit = {};
    wl_listener destroy = {};
    wl_list pending_waits = {}; // PendingFenceWait::link
    int pending_wait_count = 0;
};

// wlroots 0.20 only exposes current syncobj state publicly; locate the matching
// pending slot via the parallel public current.synced / pending.synced arrays.
const wlr_linux_drm_syncobj_surface_v1_state *surface_pending_syncobj_state(wlr_surface *surface) {
    auto *current = wlr_linux_drm_syncobj_v1_get_surface_state(surface);
    if (current == nullptr) {
        return nullptr;
    }
    const size_t n_current = surface->current.synced.size / sizeof(void *);
    const size_t n_pending = surface->pending.synced.size / sizeof(void *);
    if (n_current != n_pending) {
        return nullptr;
    }
    auto *cur_ptrs = static_cast<void *const *>(surface->current.synced.data);
    auto *pend_ptrs = static_cast<void *const *>(surface->pending.synced.data);
    for (size_t i = 0; i < n_current; ++i) {
        if (cur_ptrs[i] == current) {
            return static_cast<const wlr_linux_drm_syncobj_surface_v1_state *>(pend_ptrs[i]);
        }
    }
    return nullptr;
}

void destroy_tracked_surface(TrackedSurface *tracked) {
    PendingFenceWait *wait, *tmp;
    wl_list_for_each_safe(wait, tmp, &tracked->pending_waits, link) {
        wlr_drm_syncobj_timeline_waiter_finish(&wait->waiter);
        wl_list_remove(&wait->link);
        free(wait);
    }
    wl_list_remove(&tracked->client_commit.link);
    wl_list_remove(&tracked->commit.link);
    wl_list_remove(&tracked->destroy.link);
    wl_list_remove(&tracked->link);
    free(tracked);
}

void handle_fence_signaled(wlr_drm_syncobj_timeline_waiter *waiter) {
    PendingFenceWait *wait = wl_container_of(waiter, wait, waiter);
    TrackedSurface *tracked = wait->tracked;
    wlr_surface *surface = tracked->surface;
    const uint32_t seq = wait->cached_seq;

    // Tear down and unlink before unlocking: unlock emits surface.commit, which
    // may synchronously mutate or destroy the surface.
    wlr_drm_syncobj_timeline_waiter_finish(&wait->waiter);
    wl_list_remove(&wait->link);
    tracked->pending_wait_count--;
    free(wait);

    wlr_surface_unlock_cached(surface, seq);
}

void handle_client_commit(wl_listener *listener, void *data) {
    (void)data;
    TrackedSurface *tracked = wl_container_of(listener, tracked, client_commit);
    wlr_surface *surface = tracked->surface;

    if (surface->pending.buffer == nullptr || tracked->pending_wait_count >= kMaxPendingWaitsPerSurface) {
        return;
    }

    const wlr_linux_drm_syncobj_surface_v1_state *pending_sync = surface_pending_syncobj_state(surface);
    if (pending_sync == nullptr || pending_sync->acquire_timeline == nullptr) {
        return;
    }

    bool signaled = false;
    // WAIT_FOR_SUBMIT prevents EINVAL when a wait-before-signal point has not materialized yet.
    if (!wlr_drm_syncobj_timeline_check(pending_sync->acquire_timeline,
                                        pending_sync->acquire_point,
                                        DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT,
                                        &signaled) || signaled) {
        return;
    }

    auto *wait = static_cast<PendingFenceWait *>(calloc(1, sizeof(PendingFenceWait)));
    if (wait == nullptr) {
        return;
    }
    // DRM_IOCTL_SYNCOBJ_EVENTFD flags=0 waits for the point to materialize and signal.
    if (!wlr_drm_syncobj_timeline_waiter_init(&wait->waiter,
                                              pending_sync->acquire_timeline,
                                              pending_sync->acquire_point,
                                              /*flags=*/0,
                                              tracked->loop,
                                              handle_fence_signaled)) {
        free(wait);
        return;
    }

    wait->tracked = tracked;
    wait->cached_seq = wlr_surface_lock_pending(surface);
    wl_list_insert(tracked->pending_waits.prev, &wait->link);
    tracked->pending_wait_count++;
}

void handle_surface_commit(wl_listener *listener, void *data) {
    (void)data;
    TrackedSurface *tracked = wl_container_of(listener, tracked, commit);
    wlr_surface *surface = tracked->surface;
    if (surface->buffer == nullptr) {
        return;
    }
    wlr_dmabuf_attributes dmabuf = {};
    if (wlr_buffer_get_dmabuf(&surface->buffer->base, &dmabuf)) {
        return;
    }
    // Work around a wlroots 0.20.2 Vulkan crash: non-dmabuf textures with a
    // wait_timeline crash vulkan_sync_render_pass_release() (NULL buffer) when
    // signal_timeline is NULL (headless, window capture, fade passes).
    auto *sync = wlr_linux_drm_syncobj_v1_get_surface_state(surface);
    if (sync != nullptr && sync->acquire_timeline != nullptr) {
        wlr_drm_syncobj_timeline_unref(sync->acquire_timeline);
        sync->acquire_timeline = nullptr;
        sync->acquire_point = 0;
    }
}

void handle_surface_destroy(wl_listener *listener, void *data) {
    (void)data;
    TrackedSurface *tracked = wl_container_of(listener, tracked, destroy);
    destroy_tracked_surface(tracked);
}

void handle_new_surface(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeCommitFence, new_surface);
    auto *surface = static_cast<wlr_surface *>(data);

    auto *tracked = static_cast<TrackedSurface *>(calloc(1, sizeof(TrackedSurface)));
    if (tracked == nullptr) {
        return;
    }
    tracked->loop = wl_display_get_event_loop(server->display);
    tracked->surface = surface;
    wl_list_init(&tracked->pending_waits);

    tracked->client_commit.notify = handle_client_commit;
    wl_signal_add(&surface->events.client_commit, &tracked->client_commit);
    tracked->commit.notify = handle_surface_commit;
    wl_signal_add(&surface->events.commit, &tracked->commit);
    tracked->destroy.notify = handle_surface_destroy;
    wl_signal_add(&surface->events.destroy, &tracked->destroy);

    wl_list_insert(&server->commit_fence.tracked_surfaces, &tracked->link);
}

} // namespace

void commit_fence_init(BiomeServer *server) {
    BiomeCommitFence &state = server->commit_fence;
    state.server = server;
    wl_list_init(&state.tracked_surfaces);
    state.active = false;

    if (server->syncobj_manager == nullptr || server->compositor == nullptr) {
        return;
    }
    state.new_surface.notify = handle_new_surface;
    wl_signal_add(&server->compositor->events.new_surface, &state.new_surface);
    state.active = true;
}

void commit_fence_finish(BiomeServer *server) {
    BiomeCommitFence &state = server->commit_fence;
    if (!state.active) {
        return;
    }
    wl_list_remove(&state.new_surface.link);
    TrackedSurface *tracked, *tmp;
    wl_list_for_each_safe(tracked, tmp, &state.tracked_surfaces, link) {
        destroy_tracked_surface(tracked);
    }
    state.active = false;
}
