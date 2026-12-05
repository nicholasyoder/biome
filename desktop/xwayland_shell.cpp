// SPDX-License-Identifier: LGPL-3.0-or-later

#include "desktop/xwayland_shell.h"

#include "core/cursor.h"
#include "desktop/decoration_bridge.h"
#include "desktop/foreign_toplevel.h"
#include "desktop/switcher.h"
#include "desktop/window_menu.h"
#include "desktop/toplevel.h"
#include "desktop/workspace.h"

#include <cstdlib>
#include <cstring>

#include <xcb/xcbext.h> // xcb_poll_for_reply

static void server_new_xwayland_surface(wl_listener *listener, void *data);
static void server_xwayland_ready(wl_listener *listener, void *data);
static void server_xwayland_shell_new_surface(wl_listener *listener, void *data);
static bool xwayland_user_event(wlr_xwayland *xwayland, xcb_generic_event_t *event);
static int poll_pending_reads(void *data);
static BiomeToplevel *create_xwayland_toplevel(BiomeServer *server, wlr_xwayland_surface *xsurface);
static BiomeUnmanaged *create_unmanaged(BiomeServer *server, wlr_xwayland_surface *xsurface);
static void unmanaged_associate(wl_listener *listener, void *data);

void xwayland_init(BiomeServer *server, wlr_compositor *compositor) {
    server->xwayland.server = server;
    server->xwayland.wlr = wlr_xwayland_create(server->display, compositor, true);
    if (server->xwayland.wlr == nullptr) {
        wlr_log(WLR_ERROR, "failed to start Xwayland; X11 apps will not work");
        return;
    }
    server->xwayland.new_surface.notify = server_new_xwayland_surface;
    wl_signal_add(&server->xwayland.wlr->events.new_surface, &server->xwayland.new_surface);
    server->xwayland.ready.notify = server_xwayland_ready;
    wl_signal_add(&server->xwayland.wlr->events.ready, &server->xwayland.ready);
    server->xwayland.shell_new_surface.notify = server_xwayland_shell_new_surface;
    wl_signal_add(&server->xwayland.wlr->shell_v1->events.new_surface, &server->xwayland.shell_new_surface);
    wl_list_init(&server->xwayland.pending_reads);
    server->xwayland.reply_timer =
        wl_event_loop_add_timer(wl_display_get_event_loop(server->display), poll_pending_reads, server);
    // Runs before wlroots' own handling; returns false so wlroots still sees everything.
    server->xwayland.wlr->data = server;
    server->xwayland.wlr->user_event_handler = xwayland_user_event;
    wlr_xwayland_set_seat(server->xwayland.wlr, server->seat);
    setenv("DISPLAY", server->xwayland.wlr->display_name, true);
}

void xwayland_finish(BiomeServer *server) {
    if (server->xwayland.ewmh_ready) {
        xcb_ewmh_connection_wipe(&server->xwayland.ewmh);
    }
    if (server->xwayland.wlr == nullptr) {
        return;
    }
    wl_list_remove(&server->xwayland.new_surface.link);
    wl_list_remove(&server->xwayland.ready.link);
    wl_list_remove(&server->xwayland.shell_new_surface.link);
    wlr_xwayland_destroy(server->xwayland.wlr); // destroys surfaces, emptying pending_reads
    server->xwayland.wlr = nullptr;
    if (server->xwayland.reply_timer != nullptr) {
        wl_event_source_remove(server->xwayland.reply_timer);
        server->xwayland.reply_timer = nullptr;
    }
}

// --- Xwayland: xcb queue wake & async property reads -----------------

static xcb_connection_t *live_xwm_connection(BiomeServer *server) {
    if (server->xwayland.wlr == nullptr) {
        return nullptr;
    }
    xcb_connection_t *conn = wlr_xwayland_get_xwm_connection(server->xwayland.wlr);
    return conn != nullptr && !xcb_connection_has_error(conn) ? conn : nullptr;
}

// Reads outside wlroots' handler (even xcb_flush's) can strand X events in
// xcb's queue until the fd is readable again; a root PropertyNotify makes it so.
void xwayland_wake(BiomeServer *server) {
    xcb_connection_t *conn = live_xwm_connection(server);
    if (conn == nullptr || server->xwayland.wake_atom == 0) {
        return;
    }
    xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(conn)).data->root;
    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, root, server->xwayland.wake_atom,
        XCB_ATOM_CARDINAL, 32, 0, nullptr);
    xcb_flush(conn);
}

static void update_pending_link(BiomeToplevel *toplevel) {
    bool pending = toplevel->initial_state_pending || toplevel->wine_style_pending;
    bool linked = !wl_list_empty(&toplevel->pending_read_link);
    if (pending && !linked) {
        wl_list_insert(&toplevel->server->xwayland.pending_reads, &toplevel->pending_read_link);
    } else if (!pending && linked) {
        wl_list_remove(&toplevel->pending_read_link);
        wl_list_init(&toplevel->pending_read_link);
    }
}

static void arm_reply_timer(BiomeServer *server, int ms) {
    if (server->xwayland.reply_timer != nullptr) {
        wl_event_source_timer_update(server->xwayland.reply_timer, ms);
    }
}

void xwayland_toplevel_cancel_reads(BiomeToplevel *toplevel) {
    xcb_connection_t *conn = toplevel->server->xwayland.wlr != nullptr
        ? wlr_xwayland_get_xwm_connection(toplevel->server->xwayland.wlr) : nullptr;
    if (conn != nullptr) {
        if (toplevel->initial_state_pending) {
            xcb_discard_reply(conn, toplevel->initial_state_seq);
        }
        if (toplevel->wine_style_pending) {
            xcb_discard_reply(conn, toplevel->wine_style_seq);
        }
    }
    toplevel->initial_state_pending = false;
    toplevel->start_fullscreen = false;
    toplevel->start_maximized = false;
    toplevel->wine_style_pending = false;
    toplevel->wine_style_dirty = false;
    toplevel->wine_style_known = false;
    toplevel->wine_restore_fullscreen = false;
    update_pending_link(toplevel);
}

static bool toplevel_mapped(const BiomeToplevel *toplevel) {
    const wlr_xwayland_surface *xs = toplevel->xwayland_surface;
    return toplevel->placed && xs->surface != nullptr && xs->surface->mapped;
}

static void apply_start_state(BiomeToplevel *toplevel) {
    if (toplevel->start_fullscreen && !toplevel->fullscreen) {
        set_toplevel_fullscreen(toplevel, true);
    } else if (toplevel->start_maximized && !toplevel->maximized && !toplevel->fullscreen) {
        set_toplevel_maximized(toplevel, true);
    }
}

// wlroots only reads _NET_WM_STATE at associate, after MapNotify made it
// write its own state over the client's; this read is queued ahead of that.
static void xwayland_toplevel_map_request(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, map_request);
    BiomeServer *server = toplevel->server;
    xcb_connection_t *conn = live_xwm_connection(server);
    if (conn == nullptr || !server->xwayland.ewmh_ready) {
        return;
    }
    if (toplevel->initial_state_pending) {
        xcb_discard_reply(conn, toplevel->initial_state_seq);
    }
    toplevel->initial_state_seq = xcb_get_property(conn, 0, toplevel->xwayland_surface->window_id,
        server->xwayland.ewmh._NET_WM_STATE, XCB_ATOM_ATOM, 0, 32).sequence;
    toplevel->initial_state_pending = true;
    toplevel->start_fullscreen = false;
    toplevel->start_maximized = false;
    update_pending_link(toplevel);
    xcb_flush(conn);
}

// Returns false once answered (or failed).
static bool poll_initial_state(BiomeToplevel *toplevel, xcb_connection_t *conn) {
    xcb_get_property_reply_t *reply = nullptr;
    xcb_generic_error_t *error = nullptr;
    if (!xcb_poll_for_reply(conn, toplevel->initial_state_seq, reinterpret_cast<void **>(&reply), &error)) {
        return true;
    }
    toplevel->initial_state_pending = false;
    if (error == nullptr && reply != nullptr && reply->type == XCB_ATOM_ATOM && reply->format == 32) {
        const xcb_ewmh_connection_t &ewmh = toplevel->server->xwayland.ewmh;
        const auto *atoms = static_cast<const xcb_atom_t *>(xcb_get_property_value(reply));
        int count = xcb_get_property_value_length(reply) / static_cast<int>(sizeof(xcb_atom_t));
        bool vert = false, horz = false;
        for (int i = 0; i < count; i++) {
            toplevel->start_fullscreen |= atoms[i] == ewmh._NET_WM_STATE_FULLSCREEN;
            vert |= atoms[i] == ewmh._NET_WM_STATE_MAXIMIZED_VERT;
            horz |= atoms[i] == ewmh._NET_WM_STATE_MAXIMIZED_HORZ;
        }
        toplevel->start_maximized = vert && horz; // matches request_maximize
        if (toplevel_mapped(toplevel)) {
            apply_start_state(toplevel);
        }
    }
    free(reply);
    free(error);
    return false;
}

// Wine publishes the HWND style; some games leave fullscreen by switching
// WS_POPUP -> WS_OVERLAPPEDWINDOW without touching _NET_WM_STATE.
constexpr uint32_t kWineWsPopup = 0x80000000u;
constexpr uint32_t kWineWsCaption = 0x00c00000u;

static bool wine_popup(uint32_t style) {
    return (style & kWineWsPopup) != 0 && (style & kWineWsCaption) != kWineWsCaption;
}

static bool wine_decorated(uint32_t style) {
    return (style & kWineWsPopup) == 0 && (style & kWineWsCaption) == kWineWsCaption;
}

static void request_wine_style(BiomeToplevel *toplevel) {
    BiomeServer *server = toplevel->server;
    xcb_connection_t *conn = live_xwm_connection(server);
    if (conn == nullptr || server->xwayland.wine_style_atom == 0) {
        return;
    }
    if (toplevel->wine_style_pending) {
        toplevel->wine_style_dirty = true; // re-read once this one lands
        return;
    }
    toplevel->wine_style_seq = xcb_get_property(conn, 0, toplevel->xwayland_surface->window_id,
        server->xwayland.wine_style_atom, XCB_ATOM_CARDINAL, 0, 1).sequence;
    toplevel->wine_style_pending = true;
    update_pending_link(toplevel);
    xcb_flush(conn);
    arm_reply_timer(server, 1);
}

// Only a transition between the two unambiguous styles counts; the first
// value read is just the baseline.
static void apply_wine_style(BiomeToplevel *toplevel, uint32_t style) {
    uint32_t previous = toplevel->wine_style;
    bool known = toplevel->wine_style_known;
    toplevel->wine_style = style;
    toplevel->wine_style_known = true;
    if (!known || previous == style) {
        return;
    }
    if (wine_popup(previous) && wine_decorated(style) && toplevel->fullscreen) {
        wlr_log(WLR_INFO, "Xwayland: Wine window 0x%x went windowed, leaving fullscreen",
            toplevel->xwayland_surface->window_id);
        set_toplevel_fullscreen(toplevel, false);
        toplevel->wine_restore_fullscreen = true;
    } else if (wine_popup(style) && !wine_popup(previous) && !toplevel->fullscreen &&
               toplevel->wine_restore_fullscreen) {
        // Only undo our own exit: a bare WS_POPUP isn't a fullscreen request.
        set_toplevel_fullscreen(toplevel, true);
    }
}

static bool poll_wine_style(BiomeToplevel *toplevel, xcb_connection_t *conn) {
    xcb_get_property_reply_t *reply = nullptr;
    xcb_generic_error_t *error = nullptr;
    if (!xcb_poll_for_reply(conn, toplevel->wine_style_seq, reinterpret_cast<void **>(&reply), &error)) {
        return true;
    }
    toplevel->wine_style_pending = false;
    if (error == nullptr && reply != nullptr && reply->type == XCB_ATOM_CARDINAL && reply->format == 32 &&
        xcb_get_property_value_length(reply) == sizeof(uint32_t)) {
        uint32_t style;
        memcpy(&style, xcb_get_property_value(reply), sizeof(style));
        apply_wine_style(toplevel, style);
    } else {
        toplevel->wine_style_known = false;
        toplevel->wine_restore_fullscreen = false;
    }
    free(reply);
    free(error);
    if (toplevel->wine_style_dirty) {
        toplevel->wine_style_dirty = false;
        request_wine_style(toplevel);
    }
    return toplevel->wine_style_pending;
}

static int poll_pending_reads(void *data) {
    auto *server = static_cast<BiomeServer *>(data);
    xcb_connection_t *conn = live_xwm_connection(server);
    if (conn == nullptr || wl_list_empty(&server->xwayland.pending_reads)) {
        return 0; // a dead connection's surfaces get destroyed, cancelling these
    }
    bool waiting = false;
    BiomeToplevel *toplevel, *tmp;
    wl_list_for_each_safe(toplevel, tmp, &server->xwayland.pending_reads, pending_read_link) {
        if (toplevel->initial_state_pending) {
            waiting |= poll_initial_state(toplevel, conn);
        }
        if (toplevel->wine_style_pending) {
            waiting |= poll_wine_style(toplevel, conn);
        }
        update_pending_link(toplevel);
    }
    if (waiting) {
        arm_reply_timer(server, 5);
    }
    xwayland_wake(server);
    return 0;
}

void xwayland_toplevel_mapped(BiomeToplevel *toplevel) {
    BiomeServer *server = toplevel->server;
    if (xcb_connection_t *conn = live_xwm_connection(server); conn != nullptr && toplevel->initial_state_pending) {
        if (poll_initial_state(toplevel, conn)) {
            arm_reply_timer(server, 1);
        }
        update_pending_link(toplevel);
        xwayland_wake(server);
    }
    apply_start_state(toplevel);
    request_wine_style(toplevel); // baseline, even if Wine set it before map
}

static bool xwayland_user_event(wlr_xwayland *xwayland, xcb_generic_event_t *event) {
    auto *server = static_cast<BiomeServer *>(xwayland->data);
    if ((event->response_type & 0x7f) /* strip send_event bit */ != XCB_PROPERTY_NOTIFY ||
        server->xwayland.wine_style_atom == 0) {
        return false;
    }
    auto *ev = reinterpret_cast<xcb_property_notify_event_t *>(event);
    if (ev->atom != server->xwayland.wine_style_atom) {
        return false;
    }
    BiomeToplevel *toplevel;
    wl_list_for_each(toplevel, &server->toplevels, link) {
        if (toplevel->type == BiomeToplevelType::Xwayland && toplevel->xwayland_surface->window_id == ev->window) {
            request_wine_style(toplevel);
            break;
        }
    }
    return false;
}

// Xwayland's wl_surface got its pairing serial; don't leave the matching
// X-side message stuck in xcb's queue.
static void server_xwayland_shell_new_surface(wl_listener *listener, void *data) {
    (void)data;
    BiomeServer *server = biome_server_from(listener, BiomeXwayland, shell_new_surface);
    xwayland_wake(server);
}

// --- Xwayland: managed toplevels -------------------------------------

// The wlr_surface backing this X11 window now exists - hook up map/unmap
// (shared with xdg-shell) and create its scene node.
static void xwayland_toplevel_associate(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, associate);
    wlr_xwayland_surface *xsurface = toplevel->xwayland_surface;

    toplevel->content_tree =
        wlr_scene_subsurface_tree_create(toplevel->scene_tree, xsurface->surface);
    toplevel->content_tree->node.data = toplevel;
    // Not necessarily a fresh toplevel - an Xwayland surface can dissociate
    // and re-associate while staying mapped/maximized, so this has to use
    // the toplevel's actual current state rather than assuming false.
    wlr_scene_node_set_position(&toplevel->content_tree->node,
        decoration_border_width(toplevel, toplevel->maximized), decoration_titlebar_height(toplevel, toplevel->maximized));
    xsurface->data = toplevel->content_tree;

    toplevel->map.notify = toplevel_map;
    wl_signal_add(&xsurface->surface->events.map, &toplevel->map);
    toplevel->unmap.notify = toplevel_unmap;
    wl_signal_add(&xsurface->surface->events.unmap, &toplevel->unmap);
}

// The wlr_surface is going away, but the X11 window wrapper may persist
// (re-associated later) - wlroots destroys the scene node tied to the
// surface itself, this just drops our listeners.
static void xwayland_toplevel_dissociate(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, dissociate);
    wl_list_remove(&toplevel->map.link);
    wl_list_remove(&toplevel->unmap.link);
    toplevel->xwayland_surface->data = nullptr;
    // scene_tree (the container, and its decoration) persists in case this
    // surface re-associates later.
    toplevel->content_tree = nullptr;
}

static void xwayland_toplevel_set_title(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, set_title);
    toplevel->title_serial++;
    render_toplevel_decoration(toplevel);
    foreign_toplevel_update_title_app_id(toplevel);
}

static void xwayland_toplevel_set_class(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, set_class);
    foreign_toplevel_update_title_app_id(toplevel);
    if (toplevel->icon_resolved) {
        toplevel_update_icon(toplevel);
    }
}

static void xwayland_toplevel_set_icon(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, set_icon);
    if (toplevel->icon_resolved) {
        toplevel_update_icon(toplevel);
    }
}

static void xwayland_toplevel_set_parent(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, set_parent);
    foreign_toplevel_update_parent(toplevel);
}

static void destroy_xwayland_toplevel(BiomeToplevel *toplevel) {
    xwayland_toplevel_cancel_reads(toplevel);
    wl_list_remove(&toplevel->map_request.link);
    wl_list_remove(&toplevel->associate.link);
    wl_list_remove(&toplevel->dissociate.link);
    wl_list_remove(&toplevel->set_title.link);
    wl_list_remove(&toplevel->set_parent.link);
    wl_list_remove(&toplevel->destroy.link);
    wl_list_remove(&toplevel->request_move.link);
    wl_list_remove(&toplevel->request_resize.link);
    wl_list_remove(&toplevel->request_maximize.link);
    wl_list_remove(&toplevel->request_fullscreen.link);
    wl_list_remove(&toplevel->request_minimize.link);
    wl_list_remove(&toplevel->set_decorations.link);
    wl_list_remove(&toplevel->request_configure.link);
    wl_list_remove(&toplevel->set_override_redirect.link);
    wl_list_remove(&toplevel->request_activate.link);
    wl_list_remove(&toplevel->set_hints.link);
    wl_list_remove(&toplevel->set_class.link);
    wl_list_remove(&toplevel->set_icon.link);

    toplevel_destroy_common(toplevel);
}

static void xwayland_toplevel_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, destroy);
    destroy_xwayland_toplevel(toplevel);
}

// X11 clients may set override-redirect on an existing window (Qt reuses
// native windows); rebuild it as unmanaged, replaying the stage it reached.
static void xwayland_toplevel_set_override_redirect(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, set_override_redirect);
    BiomeServer *server = toplevel->server;
    wlr_xwayland_surface *xsurface = toplevel->xwayland_surface;
    if (!xsurface->override_redirect) {
        return;
    }
    bool associated = xsurface->surface != nullptr;
    bool mapped = associated && xsurface->surface->mapped;

    if (mapped) {
        toplevel_unmap(&toplevel->unmap, nullptr);
    }
    if (associated) {
        xwayland_toplevel_dissociate(&toplevel->dissociate, nullptr);
    }
    destroy_xwayland_toplevel(toplevel);

    BiomeUnmanaged *surface = create_unmanaged(server, xsurface);
    if (associated) {
        unmanaged_associate(&surface->associate, nullptr);
    }
    if (mapped) {
        surface->map.notify(&surface->map, nullptr);
    }
}

static void xwayland_toplevel_request_resize(wl_listener *listener, void *data) {
    auto *event = static_cast<wlr_xwayland_resize_event *>(data);
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, request_resize);
    begin_interactive(toplevel, BiomeCursorMode::Resize, event->edges, true);
}

// X11 tracks maximize as two independent axes (_NET_WM_STATE_MAXIMIZED_
// VERT/HORZ); Biome doesn't offer a partial-axis maximize, so treat
// "maximized" as both being requested together.
static void xwayland_toplevel_request_maximize(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, request_maximize);
    bool requested = toplevel->xwayland_surface->maximized_vert &&
        toplevel->xwayland_surface->maximized_horz;
    set_toplevel_maximized(toplevel, requested);
}

static void xwayland_toplevel_request_fullscreen(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, request_fullscreen);
    set_toplevel_fullscreen(toplevel, toplevel->xwayland_surface->fullscreen);
}

static void xwayland_toplevel_request_minimize(wl_listener *listener, void *data) {
    auto *event = static_cast<wlr_xwayland_minimize_event *>(data);
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, request_minimize);
    set_toplevel_minimized(toplevel, event->minimize);
}

// X11 has no activation tokens, so neither of these ever takes focus.
static void xwayland_toplevel_request_activate(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, request_activate);
    if (toplevel->xwayland_surface->surface != nullptr && toplevel->xwayland_surface->surface->mapped) {
        set_toplevel_urgent(toplevel, true);
    }
}

static void xwayland_toplevel_set_hints(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, set_hints);
    xcb_icccm_wm_hints_t *hints = toplevel->xwayland_surface->hints;
    set_toplevel_urgent(toplevel, hints != nullptr && (hints->flags & XCB_ICCCM_WM_HINT_X_URGENCY) != 0);
}

// _MOTIF_WM_HINTS changed: re-fit content and frame like the xdg decoration path.
static void xwayland_toplevel_set_decorations(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, set_decorations);
    if (!toplevel->placed || toplevel->content_tree == nullptr) {
        return;
    }
    wlr_scene_node_set_position(&toplevel->content_tree->node,
        decoration_border_width(toplevel, toplevel->maximized),
        decoration_titlebar_height(toplevel, toplevel->maximized));
    render_toplevel_decoration(toplevel);
}

// X11 clients can ask to move/resize themselves outside of an interactive
// grab (e.g. a terminal resizing to fit its font) - honored as-is, keeping
// the scene node in sync. Ignored (current geometry re-sent, per ICCCM) while
// the compositor owns the geometry.
static void xwayland_toplevel_request_configure(wl_listener *listener, void *data) {
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, request_configure);
    auto *event = static_cast<wlr_xwayland_surface_configure_event *>(data);

    if (toplevel->maximized || toplevel->fullscreen || toplevel->snap_zone != SnapZone::None) {
        wlr_xwayland_surface *xs = toplevel->xwayland_surface;
        wlr_xwayland_surface_configure(xs, xs->x, xs->y, xs->width, xs->height);
        return;
    }

    wlr_xwayland_surface_configure(toplevel->xwayland_surface,
        event->x, event->y, event->width, event->height);
    if (toplevel->content_tree) {
        toplevel_set_position(toplevel,
            event->x - decoration_border_width(toplevel, toplevel->maximized),
            event->y - decoration_titlebar_height(toplevel, toplevel->maximized));
        render_toplevel_decoration(toplevel);
    }
}

// --- Xwayland: override-redirect (unmanaged) surfaces -----------------

// X11 popups above a fullscreen window must live in layers.fullscreen. Follows
// the transient-for owner when set, else any fullscreen window on this workspace.
static wlr_scene_tree *unmanaged_target_layer(BiomeUnmanaged *s) {
    BiomeServer *server = s->server;
    for (wlr_xwayland_surface *x = s->xwayland_surface->parent; x != nullptr; x = x->parent) {
        if (!x->override_redirect) {
            if (BiomeToplevel *owner = toplevel_from_xwayland(x)) {
                return owner->scene_tree->node.parent == server->layers.fullscreen
                    ? server->layers.fullscreen : toplevel_layer(owner);
            }
        }
    }
    BiomeToplevel *t;
    wl_list_for_each(t, &server->toplevels, link) {
        if (t->scene_tree->node.parent == server->layers.fullscreen && t->workspace == server->active_workspace && !t->minimized) {
            return server->layers.fullscreen;
        }
    }
    return server->layers.toplevels;
}

static void unmanaged_reparent(BiomeUnmanaged *s) {
    wlr_scene_node_reparent(&s->scene_tree->node, unmanaged_target_layer(s));
    wlr_scene_node_raise_to_top(&s->scene_tree->node);
}

void unmanaged_update_layers(BiomeServer *server) {
    BiomeUnmanaged *s;
    wl_list_for_each(s, &server->unmanaged, link) {
        if (s->scene_tree != nullptr && s->xwayland_surface->surface->mapped) {
            unmanaged_reparent(s);
        }
    }
}

static void unmanaged_associate(wl_listener *listener, void *data) {
    (void)data;
    BiomeUnmanaged *surface = wl_container_of(listener, surface, associate);
    wlr_xwayland_surface *xsurface = surface->xwayland_surface;

    // Under layers.toplevels so it stays below layers.session_lock (server.h).
    surface->scene_tree =
        wlr_scene_subsurface_tree_create(surface->server->layers.toplevels, xsurface->surface);
    wlr_scene_node_set_position(&surface->scene_tree->node, xsurface->x, xsurface->y);

    surface->map.notify = [](wl_listener *l, void *d) {
        (void)d;
        BiomeUnmanaged *s = wl_container_of(l, s, map);
        unmanaged_reparent(s);
        if (wlr_xwayland_surface_override_redirect_wants_focus(s->xwayland_surface)) {
            grant_keyboard_focus_to_non_toplevel(s->server, s->xwayland_surface->surface);
        }
    };
    wl_signal_add(&xsurface->surface->events.map, &surface->map);

    surface->unmap.notify = [](wl_listener *l, void *d) {
        (void)d;
        BiomeUnmanaged *s = wl_container_of(l, s, unmap);
        if (s->server->seat->keyboard_state.focused_surface != s->xwayland_surface->surface) {
            return;
        }
        focus_topmost_on_active_workspace(s->server);
    };
    wl_signal_add(&xsurface->surface->events.unmap, &surface->unmap);
}

static void unmanaged_dissociate(wl_listener *listener, void *data) {
    (void)data;
    BiomeUnmanaged *surface = wl_container_of(listener, surface, dissociate);
    wl_list_remove(&surface->map.link);
    wl_list_remove(&surface->unmap.link);
    surface->scene_tree = nullptr;
}

static void destroy_unmanaged(BiomeUnmanaged *surface) {
    wl_list_remove(&surface->link);
    wl_list_remove(&surface->associate.link);
    wl_list_remove(&surface->dissociate.link);
    wl_list_remove(&surface->destroy.link);
    wl_list_remove(&surface->request_configure.link);
    wl_list_remove(&surface->set_override_redirect.link);
    free(surface);
}

static void unmanaged_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeUnmanaged *surface = wl_container_of(listener, surface, destroy);
    destroy_unmanaged(surface);
}

// Mirror of xwayland_toplevel_set_override_redirect.
static void unmanaged_set_override_redirect(wl_listener *listener, void *data) {
    (void)data;
    BiomeUnmanaged *surface = wl_container_of(listener, surface, set_override_redirect);
    BiomeServer *server = surface->server;
    wlr_xwayland_surface *xsurface = surface->xwayland_surface;
    if (xsurface->override_redirect) {
        return;
    }
    bool associated = xsurface->surface != nullptr;
    bool mapped = associated && xsurface->surface->mapped;

    if (mapped) {
        surface->unmap.notify(&surface->unmap, nullptr);
    }
    if (associated) {
        // The wl_surface lives on, so its scene tree won't go away by itself.
        wlr_scene_node_destroy(&surface->scene_tree->node);
        unmanaged_dissociate(&surface->dissociate, nullptr);
    }
    destroy_unmanaged(surface);

    BiomeToplevel *toplevel = create_xwayland_toplevel(server, xsurface);
    if (associated) {
        xwayland_toplevel_associate(&toplevel->associate, nullptr);
    }
    if (mapped) {
        toplevel_map(&toplevel->map, nullptr);
    }
}

static void unmanaged_request_configure(wl_listener *listener, void *data) {
    BiomeUnmanaged *surface = wl_container_of(listener, surface, request_configure);
    auto *event = static_cast<wlr_xwayland_surface_configure_event *>(data);
    wlr_xwayland_surface_configure(surface->xwayland_surface,
        event->x, event->y, event->width, event->height);
    if (surface->scene_tree) {
        wlr_scene_node_set_position(&surface->scene_tree->node, event->x, event->y);
    }
}

static BiomeUnmanaged *create_unmanaged(BiomeServer *server, wlr_xwayland_surface *xsurface) {
    auto *surface = static_cast<BiomeUnmanaged *>(calloc(1, sizeof(BiomeUnmanaged)));
    surface->server = server;
    surface->xwayland_surface = xsurface;
    wl_list_insert(&server->unmanaged, &surface->link);

    surface->associate.notify = unmanaged_associate;
    wl_signal_add(&xsurface->events.associate, &surface->associate);
    surface->dissociate.notify = unmanaged_dissociate;
    wl_signal_add(&xsurface->events.dissociate, &surface->dissociate);
    surface->destroy.notify = unmanaged_destroy;
    wl_signal_add(&xsurface->events.destroy, &surface->destroy);
    surface->request_configure.notify = unmanaged_request_configure;
    wl_signal_add(&xsurface->events.request_configure, &surface->request_configure);
    surface->set_override_redirect.notify = unmanaged_set_override_redirect;
    wl_signal_add(&xsurface->events.set_override_redirect, &surface->set_override_redirect);
    return surface;
}

static BiomeToplevel *create_xwayland_toplevel(BiomeServer *server, wlr_xwayland_surface *xsurface) {
    BiomeToplevel *toplevel = toplevel_create(server, BiomeToplevelType::Xwayland);
    toplevel->xwayland_surface = xsurface;

    // scene_tree is created up front (unlike content_tree, which comes and
    // goes with associate/dissociate) so the decoration survives
    // re-association.
    toplevel->scene_tree = wlr_scene_tree_create(server->layers.toplevels);
    toplevel->scene_tree->node.data = toplevel;
    create_toplevel_decoration(toplevel);

    toplevel->associate.notify = xwayland_toplevel_associate;
    wl_signal_add(&xsurface->events.associate, &toplevel->associate);
    toplevel->dissociate.notify = xwayland_toplevel_dissociate;
    wl_signal_add(&xsurface->events.dissociate, &toplevel->dissociate);
    toplevel->destroy.notify = xwayland_toplevel_destroy;
    wl_signal_add(&xsurface->events.destroy, &toplevel->destroy);
    toplevel->set_title.notify = xwayland_toplevel_set_title;
    wl_signal_add(&xsurface->events.set_title, &toplevel->set_title);
    toplevel->set_parent.notify = xwayland_toplevel_set_parent;
    wl_signal_add(&xsurface->events.set_parent, &toplevel->set_parent);
    toplevel->request_move.notify = toplevel_request_move;
    wl_signal_add(&xsurface->events.request_move, &toplevel->request_move);
    toplevel->request_resize.notify = xwayland_toplevel_request_resize;
    wl_signal_add(&xsurface->events.request_resize, &toplevel->request_resize);
    toplevel->request_maximize.notify = xwayland_toplevel_request_maximize;
    wl_signal_add(&xsurface->events.request_maximize, &toplevel->request_maximize);
    toplevel->request_fullscreen.notify = xwayland_toplevel_request_fullscreen;
    wl_signal_add(&xsurface->events.request_fullscreen, &toplevel->request_fullscreen);
    toplevel->request_minimize.notify = xwayland_toplevel_request_minimize;
    wl_signal_add(&xsurface->events.request_minimize, &toplevel->request_minimize);
    toplevel->set_decorations.notify = xwayland_toplevel_set_decorations;
    wl_signal_add(&xsurface->events.set_decorations, &toplevel->set_decorations);
    toplevel->request_configure.notify = xwayland_toplevel_request_configure;
    wl_signal_add(&xsurface->events.request_configure, &toplevel->request_configure);
    toplevel->set_override_redirect.notify = xwayland_toplevel_set_override_redirect;
    wl_signal_add(&xsurface->events.set_override_redirect, &toplevel->set_override_redirect);
    toplevel->request_activate.notify = xwayland_toplevel_request_activate;
    wl_signal_add(&xsurface->events.request_activate, &toplevel->request_activate);
    toplevel->set_hints.notify = xwayland_toplevel_set_hints;
    wl_signal_add(&xsurface->events.set_hints, &toplevel->set_hints);
    toplevel->set_class.notify = xwayland_toplevel_set_class;
    wl_signal_add(&xsurface->events.set_class, &toplevel->set_class);
    toplevel->set_icon.notify = xwayland_toplevel_set_icon;
    wl_signal_add(&xsurface->events.set_icon, &toplevel->set_icon);
    toplevel->map_request.notify = xwayland_toplevel_map_request;
    wl_signal_add(&xsurface->events.map_request, &toplevel->map_request);
    wl_list_init(&toplevel->pending_read_link);
    return toplevel;
}

static void server_new_xwayland_surface(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeXwayland, new_surface);
    auto *xsurface = static_cast<wlr_xwayland_surface *>(data);
    if (xsurface->override_redirect) {
        create_unmanaged(server, xsurface);
    } else {
        create_xwayland_toplevel(server, xsurface);
    }
}

// Appended, not replaced: xrdb-set resources stay and the last value wins.
static void publish_cursor_resources(BiomeServer *server) {
    BiomeXwayland &xw = server->xwayland;
    xcb_connection_t *conn = live_xwm_connection(server);
    if (conn == nullptr ||
        (xw.cursor_theme == xw.published_cursor_theme && xw.cursor_size == xw.published_cursor_size)) {
        return;
    }
    std::string lines = "\nXcursor.theme:\t" + xw.cursor_theme +
        "\nXcursor.size:\t" + std::to_string(xw.cursor_size) + "\n";
    xcb_window_t root = xcb_setup_roots_iterator(xcb_get_setup(conn)).data->root;
    xcb_change_property(conn, XCB_PROP_MODE_APPEND, root, XCB_ATOM_RESOURCE_MANAGER, XCB_ATOM_STRING, 8,
        static_cast<uint32_t>(lines.size()), lines.data());
    xcb_flush(conn);
    xw.published_cursor_theme = xw.cursor_theme;
    xw.published_cursor_size = xw.cursor_size;
}

static void apply_default_cursor(BiomeServer *server) {
    if (server->xwayland.wlr == nullptr || server->cursor_mgr == nullptr) {
        return;
    }
    wlr_xcursor *xcursor = wlr_xcursor_manager_get_xcursor(server->cursor_mgr, "default", 1.0f);
    if (xcursor == nullptr || xcursor->image_count == 0) {
        return;
    }
    wlr_xcursor_image *image = xcursor->images[0];
    wlr_buffer *cursor_buffer = wlr_xcursor_image_get_buffer(image);
    if (cursor_buffer != nullptr) {
        wlr_xwayland_set_cursor(server->xwayland.wlr, cursor_buffer,
            static_cast<int32_t>(image->hotspot_x), static_cast<int32_t>(image->hotspot_y));
    }
}

void xwayland_set_cursor(BiomeServer *server, const char *theme, uint32_t size) {
    server->xwayland.cursor_theme = theme != nullptr ? theme : "default";
    server->xwayland.cursor_size = size;
    apply_default_cursor(server);
    publish_cursor_resources(server);
}

// Give Xwayland a cursor image as soon as it's up - without this, X11
// clients show no cursor at all until they set their own.
static void server_xwayland_ready(wl_listener *listener, void *data) {
    (void)data;
    BiomeServer *server = biome_server_from(listener, BiomeXwayland, ready);
    BiomeXwayland &xw = server->xwayland;
    apply_default_cursor(server);

    // Blocking is fine once per X server start; the per-window reads are async.
    xcb_connection_t *conn = wlr_xwayland_get_xwm_connection(xw.wlr);
    if (conn == nullptr) {
        return;
    }
    if (xw.ewmh_ready) { // a restarted Xwayland
        xcb_ewmh_connection_wipe(&xw.ewmh);
    }
    xcb_intern_atom_cookie_t *ewmh_cookies = xcb_ewmh_init_atoms(conn, &xw.ewmh);
    const char *names[] = {"_BIOME_WAKE", "_WINE_HWND_STYLE"};
    xcb_atom_t *targets[] = {&xw.wake_atom, &xw.wine_style_atom};
    xcb_intern_atom_cookie_t cookies[2];
    for (int i = 0; i < 2; i++) {
        cookies[i] = xcb_intern_atom(conn, 0, static_cast<uint16_t>(strlen(names[i])), names[i]);
    }
    xw.ewmh_ready = xcb_ewmh_init_atoms_replies(&xw.ewmh, ewmh_cookies, nullptr) != 0;
    for (int i = 0; i < 2; i++) {
        xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(conn, cookies[i], nullptr);
        *targets[i] = reply != nullptr ? reply->atom : 0;
        free(reply);
    }

    // A fresh X server has empty resources.
    xw.published_cursor_theme.clear();
    xw.published_cursor_size = 0;
    publish_cursor_resources(server);
    xwayland_wake(server);
}
