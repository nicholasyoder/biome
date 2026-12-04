// SPDX-License-Identifier: LGPL-3.0-or-later

#include "desktop/foreign_toplevel.h"

#include "desktop/toplevel.h"

#include <cstring>

// Per-BiomeToplevel wrapper around wlr_foreign_toplevel_handle_v1 - not
// exposed outside this file, same shape as session_lock.cpp's
// BiomeLockSurface. toplevel is kept so the request_* listeners (which only
// get the handle, not the BiomeToplevel, from wlroots) can act on the real
// window.
struct BiomeForeignToplevel {
    BiomeToplevel *toplevel = nullptr;
    wlr_foreign_toplevel_handle_v1 *handle = nullptr;
    // Created right after `handle`, so clients can pair the two by creation
    // order; exists for its stable identifier.
    wlr_ext_foreign_toplevel_handle_v1 *ext_handle = nullptr;
    // Private always-enabled scene holding a second copy of the surface tree:
    // capturing scene_tree itself would skip hidden (minimized/other-workspace)
    // windows and include windows stacked above.
    wlr_scene *capture_scene = nullptr;
    wlr_ext_image_capture_source_v1 *capture_source = nullptr;
    wl_listener request_maximize = {};
    wl_listener request_minimize = {};
    wl_listener request_activate = {};
    wl_listener request_fullscreen = {};
    wl_listener request_close = {};
};

static void handle_request_maximize(wl_listener *listener, void *data) {
    BiomeForeignToplevel *wrapper = wl_container_of(listener, wrapper, request_maximize);
    auto *event = static_cast<wlr_foreign_toplevel_handle_v1_maximized_event *>(data);
    set_toplevel_maximized(wrapper->toplevel, event->maximized);
}

static void handle_request_minimize(wl_listener *listener, void *data) {
    BiomeForeignToplevel *wrapper = wl_container_of(listener, wrapper, request_minimize);
    auto *event = static_cast<wlr_foreign_toplevel_handle_v1_minimized_event *>(data);
    set_toplevel_minimized(wrapper->toplevel, event->minimized);
}

static void handle_request_activate(wl_listener *listener, void *data) {
    (void)data;
    BiomeForeignToplevel *wrapper = wl_container_of(listener, wrapper, request_activate);
    activate_toplevel(wrapper->toplevel);
}

static void handle_request_fullscreen(wl_listener *listener, void *data) {
    BiomeForeignToplevel *wrapper = wl_container_of(listener, wrapper, request_fullscreen);
    auto *event = static_cast<wlr_foreign_toplevel_handle_v1_fullscreen_event *>(data);
    set_toplevel_fullscreen(wrapper->toplevel, event->fullscreen);
}

static void handle_request_close(wl_listener *listener, void *data) {
    (void)data;
    BiomeForeignToplevel *wrapper = wl_container_of(listener, wrapper, request_close);
    close_toplevel(wrapper->toplevel);
}

static wlr_scene *create_capture_scene(BiomeServer *server, BiomeToplevel *toplevel) {
    wlr_scene *scene = wlr_scene_create();
    scene->restack_xwayland_surfaces = false;
    if (toplevel->type == BiomeToplevelType::Xdg) {
        wlr_scene_xdg_surface_create(&scene->tree, toplevel->xdg_toplevel->base);
    } else if (wlr_surface *surface = toplevel_surface(toplevel)) {
        wlr_scene_surface_create(&scene->tree, surface);
    }
    wlr_scene_node_set_enabled(&scene->tree.node, !server->session_locked);
    return scene;
}

static void handle_capture_request(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeForeignToplevels, capture_request);
    auto *request = static_cast<wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request *>(data);
    auto *wrapper = static_cast<BiomeForeignToplevel *>(request->toplevel_handle->data);
    if (server->session_locked || wrapper == nullptr || wrapper->capture_scene == nullptr) {
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr); // inert resource
        return;
    }
    // One source per toplevel, freed with capture_scene: each source owns a
    // scene output that would otherwise pile up per request.
    if (wrapper->capture_source == nullptr) {
        BiomeServer *server = wrapper->toplevel->server;
        wrapper->capture_source = wlr_ext_image_capture_source_v1_create_with_scene_node(
            &wrapper->capture_scene->tree.node, wl_display_get_event_loop(server->display),
            server->allocator, server->renderer);
    }
    if (wrapper->capture_source == nullptr) {
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, nullptr); // inert resource
        return;
    }
    wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, wrapper->capture_source);
}

void foreign_toplevel_init(BiomeServer *server) {
    server->ftl.server = server;
    server->ftl.manager = wlr_foreign_toplevel_manager_v1_create(server->display);
    server->ftl.ext_list = wlr_ext_foreign_toplevel_list_v1_create(server->display, 1);

    // Screen capture: screencopy and ext-image-copy-capture with output and per-window sources.
    server->ftl.screencopy_manager = wlr_screencopy_manager_v1_create(server->display);
    server->ftl.capture_manager = wlr_ext_image_copy_capture_manager_v1_create(server->display, 1);
    server->ftl.output_capture_source_manager =
        wlr_ext_output_image_capture_source_manager_v1_create(server->display, 1);
    server->ftl.toplevel_capture_source_manager =
        wlr_ext_foreign_toplevel_image_capture_source_manager_v1_create(server->display, 1);
    server->ftl.capture_request.notify = handle_capture_request;
    wl_signal_add(&server->ftl.toplevel_capture_source_manager->events.new_request,
                  &server->ftl.capture_request);
}

void foreign_toplevel_finish(BiomeServer *server) {
    wl_list_remove(&server->ftl.capture_request.link);
}

void foreign_toplevel_create(BiomeToplevel *toplevel) {
    BiomeServer *server = toplevel->server;
    if (server->ftl.manager == nullptr) {
        return;
    }

    auto *wrapper = static_cast<BiomeForeignToplevel *>(calloc(1, sizeof(BiomeForeignToplevel)));
    wrapper->toplevel = toplevel;
    wrapper->handle = wlr_foreign_toplevel_handle_v1_create(server->ftl.manager);
    wrapper->handle->data = wrapper;
    toplevel->foreign_toplevel = wrapper;

    wrapper->request_maximize.notify = handle_request_maximize;
    wl_signal_add(&wrapper->handle->events.request_maximize, &wrapper->request_maximize);
    wrapper->request_minimize.notify = handle_request_minimize;
    wl_signal_add(&wrapper->handle->events.request_minimize, &wrapper->request_minimize);
    wrapper->request_activate.notify = handle_request_activate;
    wl_signal_add(&wrapper->handle->events.request_activate, &wrapper->request_activate);
    wrapper->request_fullscreen.notify = handle_request_fullscreen;
    wl_signal_add(&wrapper->handle->events.request_fullscreen, &wrapper->request_fullscreen);
    wrapper->request_close.notify = handle_request_close;
    wl_signal_add(&wrapper->handle->events.request_close, &wrapper->request_close);

    foreign_toplevel_update_title_app_id(toplevel);
    foreign_toplevel_sync_state(toplevel);
    foreign_toplevel_update_outputs(toplevel);
    foreign_toplevel_update_parent(toplevel);

    if (server->ftl.ext_list != nullptr) {
        wlr_ext_foreign_toplevel_handle_v1_state ext_state = {};
        const char *title = toplevel_title(toplevel);
        const char *app_id = toplevel_app_id(toplevel);
        ext_state.title = title != nullptr ? title : "";
        ext_state.app_id = app_id != nullptr ? app_id : "";
        wrapper->ext_handle =
            wlr_ext_foreign_toplevel_handle_v1_create(server->ftl.ext_list, &ext_state);
        wrapper->ext_handle->data = wrapper;
        wrapper->capture_scene = create_capture_scene(server, toplevel);
    }

    if (server->window_workspaces_changed != nullptr) {
        server->window_workspaces_changed(server);
    }
}

void foreign_toplevel_set_capture_blank(BiomeServer *server, bool blank) {
    if (blank) {
        // Revoke active sources so clients cannot hold a live handle across a lock cycle.
        foreign_toplevel_reset_capture_sources(server);
    }
    BiomeToplevel *toplevel;
    wl_list_for_each(toplevel, &server->toplevels, link) {
        if (toplevel->foreign_toplevel != nullptr && toplevel->foreign_toplevel->capture_scene != nullptr) {
            wlr_scene_node_set_enabled(&toplevel->foreign_toplevel->capture_scene->tree.node, !blank);
        }
    }
}

void foreign_toplevel_reset_capture_sources(BiomeServer *server) {
    BiomeToplevel *toplevel;
    wl_list_for_each(toplevel, &server->toplevels, link) {
        BiomeForeignToplevel *wrapper = toplevel->foreign_toplevel;
        if (wrapper == nullptr || wrapper->capture_source == nullptr) {
            continue;
        }
        // Destroying capture_scene triggers scene_node_source's node_destroy,
        // releasing its private output's old allocator/renderer references.
        if (wrapper->capture_scene != nullptr) {
            wlr_scene_node_destroy(&wrapper->capture_scene->tree.node);
        }
        wrapper->capture_source = nullptr;
        wrapper->capture_scene = create_capture_scene(server, toplevel);
    }
}

void foreign_toplevel_destroy(BiomeToplevel *toplevel) {
    BiomeForeignToplevel *wrapper = toplevel->foreign_toplevel;
    if (wrapper == nullptr) {
        return;
    }
    BiomeServer *server = toplevel->server;
    toplevel->foreign_toplevel = nullptr;

    wl_list_remove(&wrapper->request_maximize.link);
    wl_list_remove(&wrapper->request_minimize.link);
    wl_list_remove(&wrapper->request_activate.link);
    wl_list_remove(&wrapper->request_fullscreen.link);
    wl_list_remove(&wrapper->request_close.link);

    if (wrapper->capture_scene != nullptr) {
        wlr_scene_node_destroy(&wrapper->capture_scene->tree.node);
    }
    // Sends the `closed` event to any client still holding this handle.
    wlr_foreign_toplevel_handle_v1_destroy(wrapper->handle);
    if (wrapper->ext_handle != nullptr) {
        wlr_ext_foreign_toplevel_handle_v1_destroy(wrapper->ext_handle);
    }
    free(wrapper);

    if (server->window_workspaces_changed != nullptr) {
        server->window_workspaces_changed(server);
    }
}

void foreign_toplevel_update_title_app_id(BiomeToplevel *toplevel) {
    BiomeForeignToplevel *wrapper = toplevel->foreign_toplevel;
    if (wrapper == nullptr) {
        return;
    }

    const char *title = toplevel_title(toplevel);
    const char *app_id = toplevel_app_id(toplevel);
    title = title != nullptr ? title : "";
    app_id = app_id != nullptr ? app_id : "";
    wlr_foreign_toplevel_handle_v1_set_title(wrapper->handle, title);
    wlr_foreign_toplevel_handle_v1_set_app_id(wrapper->handle, app_id);

    if (wrapper->ext_handle != nullptr) {
        wlr_ext_foreign_toplevel_handle_v1_state ext_state = {};
        ext_state.title = title;
        ext_state.app_id = app_id;
        wlr_ext_foreign_toplevel_handle_v1_update_state(wrapper->ext_handle, &ext_state);
    }
}

void foreign_toplevel_update_parent(BiomeToplevel *toplevel) {
    BiomeForeignToplevel *wrapper = toplevel->foreign_toplevel;
    if (wrapper == nullptr) {
        return;
    }
    BiomeToplevel *parent = toplevel->type == BiomeToplevelType::Xdg
        ? toplevel_from_xdg(toplevel->xdg_toplevel->parent)
        : toplevel_from_xwayland(toplevel->xwayland_surface->parent);
    // wlroots sends parent=none to children when a parent's handle is destroyed.
    BiomeForeignToplevel *parent_wrapper = parent != nullptr ? parent->foreign_toplevel : nullptr;
    wlr_foreign_toplevel_handle_v1_set_parent(wrapper->handle, parent_wrapper != nullptr ? parent_wrapper->handle : nullptr);
}

BiomeToplevel *foreign_toplevel_find_by_identifier(BiomeServer *server, const char *identifier) {
    BiomeToplevel *pos;
    wl_list_for_each(pos, &server->toplevels, link) {
        BiomeForeignToplevel *wrapper = pos->foreign_toplevel;
        if (wrapper != nullptr && wrapper->ext_handle != nullptr && wrapper->ext_handle->identifier != nullptr &&
                strcmp(wrapper->ext_handle->identifier, identifier) == 0) {
            return pos;
        }
    }
    return nullptr;
}

const char *foreign_toplevel_identifier(BiomeToplevel *toplevel) {
    BiomeForeignToplevel *wrapper = toplevel->foreign_toplevel;
    if (wrapper == nullptr || wrapper->ext_handle == nullptr) {
        return nullptr;
    }
    return wrapper->ext_handle->identifier;
}

void foreign_toplevel_sync_state(BiomeToplevel *toplevel) {
    BiomeForeignToplevel *wrapper = toplevel->foreign_toplevel;
    if (wrapper == nullptr) {
        return;
    }
    wlr_foreign_toplevel_handle_v1_set_maximized(wrapper->handle, toplevel->maximized);
    wlr_foreign_toplevel_handle_v1_set_minimized(wrapper->handle, toplevel->minimized);
    wlr_foreign_toplevel_handle_v1_set_activated(wrapper->handle, toplevel->focused);
    wlr_foreign_toplevel_handle_v1_set_fullscreen(wrapper->handle, toplevel->fullscreen);
}

// wlroots dedupes: enter on an entered output and leave on a non-entered one
// are no-ops, so no per-toplevel output set is kept here.
void foreign_toplevel_update_outputs(BiomeToplevel *toplevel) {
    BiomeForeignToplevel *wrapper = toplevel->foreign_toplevel;
    if (wrapper == nullptr) {
        return;
    }
    wlr_box frame;
    toplevel_get_frame_box(toplevel, &frame);
    BiomeOutput *output;
    wl_list_for_each(output, &toplevel->server->outputs, link) {
        // Empty for an output not in the layout (disabled).
        wlr_box output_box;
        wlr_output_layout_get_box(toplevel->server->output_layout, output->wlr, &output_box);
        wlr_box overlap;
        if (wlr_box_intersection(&overlap, &frame, &output_box)) {
            wlr_foreign_toplevel_handle_v1_output_enter(wrapper->handle, output->wlr);
        } else {
            wlr_foreign_toplevel_handle_v1_output_leave(wrapper->handle, output->wlr);
        }
    }
}
