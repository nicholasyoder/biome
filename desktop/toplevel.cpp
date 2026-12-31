// SPDX-License-Identifier: LGPL-3.0-or-later

#include "desktop/toplevel.h"

#include "core/cursor.h"
#include "core/keybindings.h"
#include "core/output.h"
#include "core/pixel_align.h"
#include "core/text_input.h"
#include "desktop/app_icon.h"
#include "desktop/decoration_bridge.h"
#include "desktop/qt_buffer.h"
#include "desktop/ext_workspace.h"
#include "desktop/foreign_toplevel.h"
#include "decoration/switcher_highlight.h"
#include "desktop/layer_shell.h"
#include "desktop/switcher.h"
#include "desktop/window_menu.h"
#include "desktop/workspace.h"
#include "desktop/xwayland_shell.h"

#include <algorithm>
#include <xcb/xproto.h>

wlr_surface *toplevel_surface(BiomeToplevel *toplevel) {
    return toplevel->type == BiomeToplevelType::Xdg
        ? toplevel->xdg_toplevel->base->surface
        : toplevel->xwayland_surface->surface;
}

void close_toplevel(BiomeToplevel *toplevel) {
    if (toplevel->type == BiomeToplevelType::Xdg) {
        wlr_xdg_toplevel_send_close(toplevel->xdg_toplevel);
    } else {
        wlr_xwayland_surface_close(toplevel->xwayland_surface);
    }
}

void toplevel_get_geometry(BiomeToplevel *toplevel, wlr_box *box) {
    if (toplevel->type == BiomeToplevelType::Xdg) {
        *box = toplevel->xdg_toplevel->base->geometry;
        return;
    }
    box->x = 0;
    box->y = 0;
    box->width = toplevel->xwayland_surface->width;
    box->height = toplevel->xwayland_surface->height;
}

void toplevel_get_frame_box(BiomeToplevel *toplevel, wlr_box *box) {
    wlr_box geo;
    toplevel_get_geometry(toplevel, &geo);
    box->x = static_cast<int>(toplevel->scene_tree->node.x);
    box->y = static_cast<int>(toplevel->scene_tree->node.y);
    box->width = decoration_border_width(toplevel, toplevel->maximized) + geo.width
        + decoration_border_right_width(toplevel, toplevel->maximized);
    box->height = decoration_titlebar_height(toplevel, toplevel->maximized) + geo.height
        + decoration_border_bottom_height(toplevel, toplevel->maximized);
}

bool toplevel_is_splash(const BiomeToplevel *toplevel) {
    if (toplevel->type != BiomeToplevelType::Xwayland || !toplevel->server->xwayland.ewmh_ready) {
        return false;
    }
    const wlr_xwayland_surface *xsurface = toplevel->xwayland_surface;
    for (size_t i = 0; i < xsurface->window_type_len; i++) {
        if (xsurface->window_type[i] == toplevel->server->xwayland.ewmh._NET_WM_WINDOW_TYPE_SPLASH) {
            return true;
        }
    }
    return false;
}

bool toplevel_decorated(const BiomeToplevel *toplevel) {
    if (toplevel->fullscreen || toplevel_is_splash(toplevel)) {
        return false;
    }
    if (toplevel->type == BiomeToplevelType::Xdg) {
        return !toplevel->xdg_client_side_decorated;
    }
    return toplevel->xwayland_surface->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL;
}

BiomeToplevel *toplevel_from_xdg(wlr_xdg_toplevel *xdg_toplevel) {
    if (xdg_toplevel == nullptr) {
        return nullptr;
    }
    auto *tree = static_cast<wlr_scene_tree *>(xdg_toplevel->base->data);
    return tree ? static_cast<BiomeToplevel *>(tree->node.data) : nullptr;
}

BiomeToplevel *toplevel_from_xwayland(wlr_xwayland_surface *xsurface) {
    if (xsurface == nullptr) {
        return nullptr;
    }
    auto *tree = static_cast<wlr_scene_tree *>(xsurface->data);
    return tree ? static_cast<BiomeToplevel *>(tree->node.data) : nullptr;
}

void toplevel_set_size(BiomeToplevel *toplevel, int x, int y, int width, int height) {
    if (toplevel->type == BiomeToplevelType::Xdg) {
        wlr_xdg_toplevel_set_size(toplevel->xdg_toplevel, width, height);
    } else {
        wlr_xwayland_surface_configure(toplevel->xwayland_surface,
            static_cast<int16_t>(x), static_cast<int16_t>(y),
            static_cast<uint16_t>(width), static_cast<uint16_t>(height));
    }
}

void toplevel_sync_position(BiomeToplevel *toplevel, int x, int y) {
    if (toplevel->type == BiomeToplevelType::Xwayland) {
        wlr_xwayland_surface_configure(toplevel->xwayland_surface,
            static_cast<int16_t>(x), static_cast<int16_t>(y),
            toplevel->xwayland_surface->width, toplevel->xwayland_surface->height);
    }
}

void toplevel_set_position(BiomeToplevel *toplevel, int x, int y) {
    wlr_scene_node_set_position(&toplevel->scene_tree->node, x, y);
    foreign_toplevel_update_outputs(toplevel);
    text_input_update_popups(toplevel->server);
}

void toplevel_align_to_pixels(BiomeToplevel *toplevel) {
    BiomeServer *server = toplevel->server;
    // X11 clients draw at 1x and are scaled anyway.
    if (toplevel->type != BiomeToplevelType::Xdg || !toplevel->placed || toplevel->maximized ||
            toplevel->fullscreen || toplevel->snap.active() || toplevel->reposition_pending ||
            server->grab.toplevel == toplevel) {
        return;
    }
    wlr_output *output = toplevel_content_output(toplevel);
    if (output == nullptr) {
        return;
    }
    wlr_box out_box, geo;
    wlr_output_layout_get_box(server->output_layout, output, &out_box);
    toplevel_get_geometry(toplevel, &geo);
    const wlr_surface_state &surface = toplevel->xdg_toplevel->base->surface->current;
    // The surface's origin, which with client-side shadows is outside the geometry.
    const int x = toplevel->scene_tree->node.x + decoration_border_width(toplevel, false) - geo.x - out_box.x;
    const int y = toplevel->scene_tree->node.y + decoration_titlebar_height(toplevel, false) - geo.y - out_box.y;
    const int dx = pixel_sharp_offset(x, surface.width, output->scale) - x;
    const int dy = pixel_sharp_offset(y, surface.height, output->scale) - y;
    if (dx != 0 || dy != 0) {
        toplevel_set_position(toplevel, toplevel->scene_tree->node.x + dx, toplevel->scene_tree->node.y + dy);
    }
}

void set_toplevel_focused(BiomeToplevel *toplevel, bool focused) {
    if (toplevel == nullptr) {
        return;
    }
    toplevel->focused = focused;
    if (focused) {
        toplevel->server->activated_toplevel = toplevel;
    } else if (toplevel->server->activated_toplevel == toplevel) {
        toplevel->server->activated_toplevel = nullptr;
    }
    if (focused) {
        set_toplevel_urgent(toplevel, false);
    }
    render_toplevel_decoration(toplevel);
    foreign_toplevel_sync_state(toplevel);
}

void activate_toplevel(BiomeToplevel *toplevel) {
    BiomeServer *server = toplevel->server;
    if (server->session_locked) {
        return;
    }
    // focus_toplevel() alone leaves a minimized or other-workspace window hidden.
    if (toplevel->workspace != server->active_workspace) {
        switch_workspace(server, toplevel->workspace);
    }
    set_toplevel_minimized(toplevel, false);
    focus_toplevel(toplevel);
}

void set_toplevel_urgent(BiomeToplevel *toplevel, bool urgent) {
    if (toplevel->urgent == urgent || (urgent && toplevel->focused)) {
        return;
    }
    toplevel->urgent = urgent;
    render_toplevel_decoration(toplevel);
    ext_workspace_sync_state(toplevel->server);
}

// The toplevel surface is, or whose xdg_popup chain is rooted on; null for
// layer surfaces, layer-owned popups and parentless Xwayland unmanaged surfaces.
static BiomeToplevel *toplevel_owning_surface(wlr_surface *surface) {
    wlr_xdg_popup *popup;
    while (surface != nullptr && (popup = wlr_xdg_popup_try_from_wlr_surface(surface)) != nullptr) {
        surface = popup->parent;
    }
    if (surface == nullptr) {
        return nullptr;
    }
    if (wlr_xdg_toplevel *xdg = wlr_xdg_toplevel_try_from_wlr_surface(surface)) {
        return toplevel_from_xdg(xdg);
    }
    wlr_xwayland_surface *xsurface = wlr_xwayland_surface_try_from_wlr_surface(surface);
    // An override-redirect popup belongs to its transient-for owner, if any.
    while (xsurface != nullptr && xsurface->override_redirect) {
        xsurface = xsurface->parent;
    }
    return xsurface != nullptr ? toplevel_from_xwayland(xsurface) : nullptr;
}

void clear_focused_toplevel(BiomeServer *server) {
    BiomeToplevel *prev = server->activated_toplevel;
    if (prev == nullptr) {
        return;
    }
    if (prev->type == BiomeToplevelType::Xdg) {
        wlr_xdg_toplevel_set_activated(prev->xdg_toplevel, false);
    } else {
        wlr_xwayland_surface_activate(prev->xwayland_surface, false);
    }
    set_toplevel_focused(prev, false);
}

void clear_keyboard_focus(BiomeServer *server) {
    clear_focused_toplevel(server);
    wlr_seat_keyboard_notify_clear_focus(server->seat);
}

// A top/overlay `exclusive` layer surface keeps focus from every other client.
static bool exclusive_layer_blocks(BiomeServer *server, wlr_surface *surface) {
    wlr_surface *exclusive = layer_shell_exclusive_focus(server);
    return exclusive != nullptr && surface != nullptr
        && wl_resource_get_client(exclusive->resource) != wl_resource_get_client(surface->resource);
}

void grant_keyboard_focus_to_non_toplevel(BiomeServer *server, wlr_surface *surface) {
    // While locked only lock surfaces may take focus (e.g. a popup's unmap handing it to the panel).
    if (server->session_locked && wlr_session_lock_surface_v1_try_from_wlr_surface(surface) == nullptr) {
        return;
    }
    if (exclusive_layer_blocks(server, surface)) {
        return;
    }
    // A window's own menu keeps it activated, as in Mutter/KWin.
    BiomeToplevel *owner = toplevel_owning_surface(surface);
    if (owner == nullptr ||
            owner != toplevel_owning_surface(server->seat->keyboard_state.focused_surface)) {
        clear_focused_toplevel(server);
    }
    wlr_seat *seat = server->seat;
    wlr_keyboard *keyboard = text_input_source_keyboard(server);
    uint32_t keycodes[WLR_KEYBOARD_KEYS_CAP];
    const size_t num_keycodes = keys_for_enter(server, keyboard, keycodes);
    wlr_seat_keyboard_enter(seat, surface, keycodes, num_keycodes,
        keyboard ? &keyboard->modifiers : nullptr);
}

// Only the topmost window on an output may sit in layers.fullscreen: focusing
// another window drops that output's fullscreen ones to layers.toplevels (as
// Mutter/KWin do), so Alt-Tab and transient dialogs can come above them.
static void restack_fullscreen_for_focus(BiomeToplevel *toplevel) {
    BiomeServer *server = toplevel->server;
    if (toplevel->fullscreen) {
        wlr_scene_node_reparent(&toplevel->scene_tree->node, server->layers.fullscreen);
    } else {
        wlr_output *output = toplevel_content_output(toplevel);
        BiomeToplevel *t;
        wl_list_for_each(t, &server->toplevels, link) {
            if (t != toplevel && t->scene_tree->node.parent == server->layers.fullscreen
                    && toplevel_content_output(t) == output) {
                wlr_scene_node_reparent(&t->scene_tree->node, toplevel_layer(t));
            }
        }
    }
    unmanaged_update_layers(server);
}

// Keyboard focus only (and, for Xwayland, the X11 stacking order with it).
void focus_toplevel(BiomeToplevel *toplevel) {
    if (toplevel == nullptr) {
        return;
    }
    BiomeServer *server = toplevel->server;
    // The chokepoint for click- and map-focus; the lock surfaces keep focus.
    if (server->session_locked) {
        return;
    }
    wlr_surface *surface = toplevel_surface(toplevel);
    wlr_seat *seat = server->seat;
    wlr_surface *prev_surface = seat->keyboard_state.focused_surface;
    if (prev_surface == surface || exclusive_layer_blocks(server, surface)) {
        return;
    }
    // Returning from the toplevel's own popup: it's still activated, and a
    // deactivate/reactivate round trip would flicker foreign-toplevel state.
    bool from_own_popup = toplevel_owning_surface(prev_surface) == toplevel;
    if (!from_own_popup) {
        clear_focused_toplevel(server);
    }
    wlr_keyboard *keyboard = text_input_source_keyboard(server);
    restack_fullscreen_for_focus(toplevel);
    wlr_scene_node_raise_to_top(&toplevel->scene_tree->node);
    wl_list_remove(&toplevel->link);
    wl_list_insert(&server->toplevels, &toplevel->link);
    if (toplevel->type == BiomeToplevelType::Xdg) {
        wlr_xdg_toplevel_set_activated(toplevel->xdg_toplevel, true);
    } else {
        wlr_xwayland_surface_activate(toplevel->xwayland_surface, true);
        // wlr_scene_node_raise_to_top only reorders our own render tree;
        // Xwayland windows also need their X11 stacking order raised, since
        // X11 clients (e.g. submenus) may position relative to it.
        wlr_xwayland_surface_restack(toplevel->xwayland_surface, nullptr, XCB_STACK_MODE_ABOVE);
    }
    set_toplevel_focused(toplevel, true);
    uint32_t keycodes[WLR_KEYBOARD_KEYS_CAP];
    const size_t num_keycodes = keys_for_enter(server, keyboard, keycodes);
    const wlr_keyboard_modifiers *modifiers = keyboard ? &keyboard->modifiers : nullptr;
    // xdg_popup_unmap runs before wlroots ends the popup's keyboard grab,
    // whose .enter is a no-op - bypass it or the enter is silently dropped.
    if (from_own_popup) {
        wlr_seat_keyboard_enter(seat, surface, keycodes, num_keycodes, modifiers);
    } else {
        wlr_seat_keyboard_notify_enter(seat, surface, keycodes, num_keycodes, modifiers);
    }
}

// See declaration in toplevel.h.
wlr_box output_target_box(BiomeServer *server, wlr_output *wlr_output) {
    wlr_box box = {};
    wlr_output_layout_get_box(server->output_layout, wlr_output, &box);
    if (wlr_box_empty(&box)) {
        return box;
    }
    BiomeOutput *output = biome_output_from_wlr(server, wlr_output);
    if (output == nullptr) {
        return box;
    }
    wlr_box usable = output->usable_area;
    if (usable.width <= 0 || usable.height <= 0) {
        return box;
    }
    return wlr_box{box.x + usable.x, box.y + usable.y, usable.width, usable.height};
}

// Used for maximize/fullscreen target selection - a single-point test on the
// window's corner picks the wrong monitor whenever the window straddles a
// seam with most of its area on the far side.
wlr_output *output_with_largest_overlap(BiomeServer *server, const wlr_box &window_box) {
    wlr_output *best = nullptr;
    int best_area = 0;
    BiomeOutput *candidate;
    wl_list_for_each(candidate, &server->outputs, link) {
        wlr_box output_box = {};
        wlr_output_layout_get_box(server->output_layout, candidate->wlr, &output_box);
        wlr_box overlap;
        if (!wlr_box_intersection(&overlap, &window_box, &output_box)) {
            continue;
        }
        int area = overlap.width * overlap.height;
        if (area > best_area) {
            best_area = area;
            best = candidate->wlr;
        }
    }
    return best;
}

// Clamps a visible-content top-left so the *decorated* frame (not just the
// content's top-left) stays inside `target`.
static void clamp_content_into_box(BiomeToplevel *toplevel, const wlr_box &target, int width, int height,
                                   int *vis_x, int *vis_y) {
    int border = decoration_border_width(toplevel, false);
    int border_right = decoration_border_right_width(toplevel, false);
    int titlebar = decoration_titlebar_height(toplevel, false);
    int border_bottom = decoration_border_bottom_height(toplevel, false);
    int min_x = target.x + border;
    int min_y = target.y + titlebar;
    *vis_x = std::clamp(*vis_x, min_x, std::max(min_x, target.x + target.width - width - border_right));
    *vis_y = std::clamp(*vis_y, min_y, std::max(min_y, target.y + target.height - height - border_bottom));
}

BiomeToplevel *toplevel_parent(BiomeToplevel *toplevel) {
    return toplevel->type == BiomeToplevelType::Xdg
        ? toplevel_from_xdg(toplevel->xdg_toplevel->parent)
        : toplevel_from_xwayland(toplevel->xwayland_surface->parent);
}

static wlr_output *cursor_output(BiomeServer *server) {
    return wlr_output_layout_output_at(server->output_layout, server->cursor->x, server->cursor->y);
}

// The output the toplevel's visible content currently overlaps the most.
wlr_output *toplevel_content_output(BiomeToplevel *toplevel) {
    double vis_x = toplevel->scene_tree->node.x + decoration_border_width(toplevel, toplevel->maximized);
    double vis_y = toplevel->scene_tree->node.y + decoration_titlebar_height(toplevel, toplevel->maximized);
    wlr_box geo;
    toplevel_get_geometry(toplevel, &geo);
    wlr_box window_box = {static_cast<int>(vis_x), static_cast<int>(vis_y), geo.width, geo.height};
    return output_with_largest_overlap(toplevel->server, window_box);
}

// Where a not-yet-placed toplevel will land: its parent's output, else the cursor's.
static wlr_output *initial_placement_output(BiomeToplevel *toplevel) {
    BiomeToplevel *parent = toplevel_parent(toplevel);
    wlr_output *output = parent != nullptr && parent->placed ? toplevel_content_output(parent) : nullptr;
    return output != nullptr ? output : cursor_output(toplevel->server);
}

// Sets the toplevel's position after a pre-map configure (see
// toplevel_configure_premap) if the client's first buffer acked it and the
// target is still on an output. Otherwise drops the pre-map state so
// toplevel_map's map-time path redoes it. Returns whether it placed.
static bool place_premap_toplevel(BiomeToplevel *toplevel) {
    if (!toplevel->premap_pending) {
        return false;
    }
    toplevel->premap_pending = false;
    wlr_box target = toplevel->premap_target;
    bool acked = static_cast<int32_t>(toplevel->xdg_toplevel->base->current.configure_serial -
        toplevel->premap_serial) >= 0;
    if (!acked || output_with_largest_overlap(toplevel->server, target) == nullptr) {
        toplevel->maximized = false;
        if (toplevel->fullscreen) {
            toplevel->fullscreen = false;
            wlr_scene_node_reparent(&toplevel->scene_tree->node, toplevel_layer(toplevel));
        }
        wlr_scene_node_set_position(&toplevel->content_tree->node,
            decoration_border_width(toplevel, false), decoration_titlebar_height(toplevel, false));
        return false;
    }
    BiomeToplevel *parent = toplevel_parent(toplevel);
    toplevel->workspace = parent != nullptr ? parent->workspace : toplevel->server->active_workspace;
    toplevel_set_position(toplevel,
        target.x - decoration_border_width(toplevel, toplevel->maximized),
        target.y - decoration_titlebar_height(toplevel, toplevel->maximized));
    toplevel->placed = true;
    update_toplevel_visibility(toplevel);
    return true;
}

void place_new_toplevel(BiomeToplevel *toplevel) {
    BiomeServer *server = toplevel->server;

    if (toplevel->type == BiomeToplevelType::Xdg && place_premap_toplevel(toplevel)) {
        return;
    }

    wlr_box geo;
    toplevel_get_geometry(toplevel, &geo);
    int width = geo.width > 0 ? geo.width : 0;
    int height = geo.height > 0 ? geo.height : 0;

    BiomeToplevel *parent = toplevel_parent(toplevel);

    // (vis_x, vis_y): desired top-left of the visible content, ignoring our
    // border - the scene node position (border subtracted) is derived from
    // this below.
    int vis_x, vis_y;

    if (parent != nullptr) {
        wlr_box parent_geo;
        toplevel_get_geometry(parent, &parent_geo);
        int parent_vis_x = static_cast<int>(parent->scene_tree->node.x)
            + decoration_border_width(parent, parent->maximized) + parent_geo.x;
        int parent_vis_y = static_cast<int>(parent->scene_tree->node.y)
            + decoration_titlebar_height(parent, parent->maximized) + parent_geo.y;
        vis_x = parent_vis_x + (parent_geo.width - width) / 2;
        vis_y = parent_vis_y + (parent_geo.height - height) / 2;
        toplevel->workspace = parent->workspace;
    } else {
        // Center on the output under the cursor (falling back to the whole
        // layout's box - see output_target_box - if the cursor isn't over
        // any output yet), not the combined multi-output layout box: on a
        // multi-monitor rig with differently-sized outputs, the combined
        // box's center frequently falls near the seam between two outputs
        // rather than the middle of either one.
        wlr_box target = output_target_box(server, cursor_output(server));
        if (wlr_box_empty(&target)) {
            return;
        }
        int index = static_cast<int>(wl_list_length(&server->toplevels)) % 8;
        int cascade = toplevel_is_splash(toplevel) ? 0 : index * 24;
        vis_x = target.x + (target.width - width) / 2 + cascade;
        vis_y = target.y + (target.height - height) / 2 + cascade;
        toplevel->workspace = server->active_workspace;

        // A remembered/default size near the output's size would otherwise
        // push the titlebar or trailing border off-screen.
        clamp_content_into_box(toplevel, target, width, height, &vis_x, &vis_y);
    }

    // A freshly placed toplevel is never already maximized.
    toplevel_set_position(toplevel,
        vis_x - decoration_border_width(toplevel, false), vis_y - decoration_titlebar_height(toplevel, false));
    toplevel_sync_position(toplevel, vis_x, vis_y);
    toplevel->placed = true;
    update_toplevel_visibility(toplevel);
}

// Tucks a tiled xdg content box's top/left edge under the frame or panel by a
// pixel in the rare case it couldn't be drawn sharp (see pixel_align.h).
static wlr_box pixel_sharp_content(BiomeToplevel *toplevel, wlr_output *output, wlr_box content) {
    if (toplevel->type != BiomeToplevelType::Xdg || output == nullptr) {
        return content;
    }
    wlr_box out_box;
    wlr_output_layout_get_box(toplevel->server->output_layout, output, &out_box);
    const int dx = pixel_sharp_growth(content.x - out_box.x, content.width, output->scale);
    const int dy = pixel_sharp_growth(content.y - out_box.y, content.height, output->scale);
    return {content.x - dx, content.y - dy, content.width + dx, content.height + dy};
}

// Maximized content box on `output` - the full output layout extents if
// it's nullptr.
static wlr_box maximize_box_on(BiomeToplevel *toplevel, wlr_output *output) {
    wlr_box box = output_target_box(toplevel->server, output);
    if (wlr_box_empty(&box)) {
        return box;
    }

    // box is the space a maximized window should fill - the whole output,
    // shrunk by any exclusive-zone layer surface's reservation (see
    // output_target_box()) - inset further by the decorated frame's
    // border/titlebar so this returns the *content* area
    // (toplevel_set_size()/set_toplevel_maximized() add the border/
    // titlebar back to get the outer frame position). Left uninset, the
    // frame would end up larger than the box it's meant to fill.
    //
    // Hardcodes the *maximized* metrics (true, not toplevel->maximized) - a
    // theme can size a maximized window's border differently, and it's that
    // state's metrics the inset needs to reserve room for.
    int left = decoration_border_width(toplevel, true);
    int top = decoration_titlebar_height(toplevel, true);
    int right = decoration_border_right_width(toplevel, true);
    int bottom = decoration_border_bottom_height(toplevel, true);
    wlr_box content = {
        box.x + left,
        box.y + top,
        box.width - left - right,
        box.height - top - bottom,
    };
    return pixel_sharp_content(toplevel, output, content);
}

// Called before toplevel->maximized flips to true, so it still reflects the
// window's current on-screen frame.
static wlr_box maximize_target_box(BiomeToplevel *toplevel, wlr_output *output = nullptr) {
    return maximize_box_on(toplevel, output != nullptr ? output : toplevel_content_output(toplevel));
}

// Moves/resizes to `target` (visible content box) under the toplevel's
// current maximized/fullscreen metrics. For xdg the node position waits for
// the configure ack - see reposition_pending's declaration; the caller must
// store the serial from its wlr_xdg_toplevel_set_* call. An empty target
// (xdg only: restore box unknown, see toplevel_configure_premap) lets the
// client pick its size and centers it once acked.
static void apply_target_box(BiomeToplevel *toplevel, const wlr_box &target) {
    int node_x = target.x - decoration_border_width(toplevel, toplevel->maximized);
    int node_y = target.y - decoration_titlebar_height(toplevel, toplevel->maximized);
    if (toplevel->type == BiomeToplevelType::Xdg) {
        toplevel->reposition_pending = true;
        toplevel->reposition_center = wlr_box_empty(&target);
        toplevel->reposition_pending_x = node_x;
        toplevel->reposition_pending_y = node_y;
    } else {
        toplevel_set_position(toplevel, node_x, node_y);
    }
    toplevel_set_size(toplevel, target.x, target.y, target.width, target.height);
    toplevel_sync_position(toplevel, target.x, target.y);
}

void set_toplevel_maximized(BiomeToplevel *toplevel, bool maximized, wlr_output *output) {
    if (toplevel->maximized == maximized) {
        return;
    }

    // Fullscreen keeps its geometry; only the flag and the box restored on exit change.
    if (toplevel->fullscreen) {
        if (maximized) {
            wlr_box max_box = maximize_target_box(toplevel, output);
            if (wlr_box_empty(&max_box)) {
                return;
            }
            if (!toplevel->snap.active()) {
                toplevel->restore_box = toplevel->fullscreen_restore_box;
            }
            toplevel->fullscreen_restore_box = max_box;
            toplevel->maximized = true;
            toplevel->snap = {};
        } else {
            toplevel->fullscreen_restore_box = toplevel->restore_box;
            toplevel->maximized = false;
        }
        if (toplevel->type == BiomeToplevelType::Xdg) {
            wlr_xdg_toplevel_set_maximized(toplevel->xdg_toplevel, maximized);
        } else {
            wlr_xwayland_surface_set_maximized(toplevel->xwayland_surface, maximized, maximized);
        }
        foreign_toplevel_sync_state(toplevel);
        return;
    }

    wlr_box old_geo;
    toplevel_get_geometry(toplevel, &old_geo);

    wlr_box target;
    if (maximized) {
        // A snapped window's restore_box already holds the floating box.
        if (!toplevel->snap.active()) {
            toplevel->restore_box.x = static_cast<int>(toplevel->scene_tree->node.x) +
                decoration_border_width(toplevel, toplevel->maximized);
            toplevel->restore_box.y = static_cast<int>(toplevel->scene_tree->node.y) +
                decoration_titlebar_height(toplevel, toplevel->maximized);
            toplevel->restore_box.width = old_geo.width;
            toplevel->restore_box.height = old_geo.height;
        }

        target = maximize_target_box(toplevel, output);
        if (wlr_box_empty(&target)) {
            return;
        }
        toplevel->maximized = true;
        toplevel->snap = {};
    } else {
        target = toplevel->restore_box;
        toplevel->maximized = false;
    }

    apply_target_box(toplevel, target);

    if (toplevel->type == BiomeToplevelType::Xdg) {
        wlr_xdg_toplevel_set_tiled(toplevel->xdg_toplevel, 0);
        // wlr_xdg_toplevel_set_maximized schedules (or joins an
        // already-scheduled) configure and returns its serial - the size
        // set above, if any, coalesces into the same configure, so this is
        // the serial reposition_pending needs to see acked.
        toplevel->reposition_pending_serial = wlr_xdg_toplevel_set_maximized(toplevel->xdg_toplevel, maximized);
    } else {
        wlr_xwayland_surface_set_maximized(toplevel->xwayland_surface, maximized, maximized);
    }
    render_toplevel_decoration(toplevel);
    foreign_toplevel_sync_state(toplevel);
}

// Visible content box for a snapped (non-maximized) frame in slot; empty if
// the output is unknown or too small to hold the decoration.
static wlr_box snap_target_box(BiomeToplevel *toplevel, SnapSlot slot, wlr_output *output) {
    wlr_box area = output_target_box(toplevel->server, output);
    if (wlr_box_empty(&area)) {
        return area;
    }
    wlr_box frame = snap_frame_box(area, slot);
    int left = decoration_border_width(toplevel, false);
    int top = decoration_titlebar_height(toplevel, false);
    wlr_box content = {frame.x + left, frame.y + top,
        frame.width - left - decoration_border_right_width(toplevel, false),
        frame.height - top - decoration_border_bottom_height(toplevel, false)};
    if (content.width <= 0 || content.height <= 0) {
        return {};
    }
    return pixel_sharp_content(toplevel, output, content);
}

void toplevel_clear_snap(BiomeToplevel *toplevel) {
    if (!toplevel->snap.active()) {
        return;
    }
    toplevel->snap = {};
    if (toplevel->type == BiomeToplevelType::Xdg) {
        wlr_xdg_toplevel_set_tiled(toplevel->xdg_toplevel, 0);
    }
}

void set_toplevel_snapped_slot(BiomeToplevel *toplevel, SnapSlot slot, wlr_output *output) {
    if (toplevel->fullscreen) {
        return;
    }
    toplevel->snap_linked_edges = 0;
    if (!slot.active()) {
        if (!toplevel->snap.active()) {
            return;
        }
        toplevel->snap = {};
        apply_target_box(toplevel, toplevel->restore_box);
        if (toplevel->type == BiomeToplevelType::Xdg) {
            toplevel->reposition_pending_serial = wlr_xdg_toplevel_set_tiled(toplevel->xdg_toplevel, 0);
        }
        render_toplevel_decoration(toplevel);
        return;
    }

    bool was_maximized = toplevel->maximized;
    if (!toplevel->snap.active() && !was_maximized) {
        wlr_box geo;
        toplevel_get_geometry(toplevel, &geo);
        toplevel->restore_box = {
            static_cast<int>(toplevel->scene_tree->node.x) + decoration_border_width(toplevel, false),
            static_cast<int>(toplevel->scene_tree->node.y) + decoration_titlebar_height(toplevel, false),
            geo.width, geo.height};
    }
    // Un-maximize first so the target uses the normal border metrics.
    toplevel->maximized = false;
    wlr_box target = snap_target_box(toplevel, slot, output != nullptr ? output : toplevel_content_output(toplevel));
    if (wlr_box_empty(&target)) {
        toplevel->maximized = was_maximized;
        return;
    }
    toplevel->snap = slot;
    apply_target_box(toplevel, target);
    if (toplevel->type == BiomeToplevelType::Xdg) {
        if (was_maximized) {
            wlr_xdg_toplevel_set_maximized(toplevel->xdg_toplevel, false);
        }
        toplevel->reposition_pending_serial =
            wlr_xdg_toplevel_set_tiled(toplevel->xdg_toplevel, snap_tiled_edges(slot));
    } else if (was_maximized) {
        wlr_xwayland_surface_set_maximized(toplevel->xwayland_surface, false, false);
    }
    render_toplevel_decoration(toplevel);
    foreign_toplevel_sync_state(toplevel);
}

static void toplevel_min_frame_size(BiomeToplevel *toplevel, int *width, int *height) {
    if (toplevel->type == BiomeToplevelType::Xdg) {
        *width = toplevel->xdg_toplevel->current.min_width;
        *height = toplevel->xdg_toplevel->current.min_height;
    } else if (const xcb_size_hints_t *hints = toplevel->xwayland_surface->size_hints;
            hints != nullptr && (hints->flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE)) {
        *width = hints->min_width;
        *height = hints->min_height;
    }
    *width += decoration_border_width(toplevel, false) + decoration_border_right_width(toplevel, false);
    *height += decoration_titlebar_height(toplevel, false) + decoration_border_bottom_height(toplevel, false);
}

// Collects visible non-dragged toplevels on `output` in front-to-back scene order.
static void collect_snap_scene_windows(BiomeServer *server, wlr_output *output, BiomeToplevel *exclude,
        std::vector<BiomeToplevel *> &out_toplevels, std::vector<SnapSceneWindow> &out_windows) {
    auto visit_tree = [&](wlr_scene_tree *tree) {
        if (tree == nullptr) {
            return;
        }
        wlr_scene_node *node;
        wl_list_for_each_reverse(node, &tree->children, link) {
            if (node->type != WLR_SCENE_NODE_TREE || node->data == nullptr) {
                continue;
            }
            auto *t = static_cast<BiomeToplevel *>(node->data);
            if (t == exclude || !t->placed || t->minimized || t->fullscreen ||
                    t->workspace != server->active_workspace || toplevel_content_output(t) != output) {
                continue;
            }
            wlr_box frame = {};
            toplevel_get_frame_box(t, &frame);
            out_toplevels.push_back(t);
            int min_width = 0, min_height = 0;
            toplevel_min_frame_size(t, &min_width, &min_height);
            out_windows.push_back({t->maximized, t->snap, frame, min_width, min_height});
        }
    };
    visit_tree(server->layers.above);
    visit_tree(server->layers.toplevels);
}

void set_toplevel_snapped(BiomeToplevel *toplevel, SnapZone zone, wlr_output *output) {
    if (toplevel->fullscreen) {
        return;
    }
    if (zone == SnapZone::Top) {
        set_toplevel_maximized(toplevel, true, output);
        return;
    }
    SnapSlot slot = snap_slot_for_zone(zone);
    if (slot.active()) {
        wlr_output *target_output = output != nullptr ? output : toplevel_content_output(toplevel);
        wlr_box area = output_target_box(toplevel->server, target_output);
        if (target_output != nullptr && !wlr_box_empty(&area)) {
            std::vector<BiomeToplevel *> scene_toplevels;
            std::vector<SnapSceneWindow> windows;
            collect_snap_scene_windows(toplevel->server, target_output, toplevel, scene_toplevels, windows);
            slot = snap_glue_slot(area, windows, slot);
            for (const SnapReflow &move : snap_companion_reflow(area, windows, slot)) {
                set_toplevel_snapped_slot(scene_toplevels[move.window_index], move.slot, target_output);
            }
        }
    }
    set_toplevel_snapped_slot(toplevel, slot, output);
}

bool snap_resize_begin(BiomeToplevel *toplevel, uint32_t *edges) {
    BiomeServer *server = toplevel->server;
    if (!toplevel->snap.active()) {
        return false;
    }
    wlr_output *output = toplevel_content_output(toplevel);
    const wlr_box area = output_target_box(server, output);
    // In front even if another window covers it, so it always takes part.
    std::vector<BiomeToplevel *> toplevels = {toplevel};
    std::vector<SnapSceneWindow> windows(1);
    windows[0].slot = toplevel->snap;
    toplevel_min_frame_size(toplevel, &windows[0].min_width, &windows[0].min_height);
    collect_snap_scene_windows(server, output, toplevel, toplevels, windows);

    uint32_t dragged = 0;
    for (uint32_t edge : {WLR_EDGE_LEFT, WLR_EDGE_RIGHT, WLR_EDGE_TOP, WLR_EDGE_BOTTOM}) {
        if (!(*edges & edge)) {
            continue;
        }
        const SnapLine line = snap_shared_line(area, windows, 0, edge);
        if (line.links.empty()) {
            continue;
        }
        dragged |= edge;
        for (const SnapLink &link : line.links) {
            toplevels[link.window_index]->snap_linked_edges |= link.edge;
        }
        if (edge & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) {
            server->grab.x = server->cursor->x - line.pos;
            server->grab.snap_x_lo = line.lo;
            server->grab.snap_x_hi = line.hi;
        } else {
            server->grab.y = server->cursor->y - line.pos;
            server->grab.snap_y_lo = line.lo;
            server->grab.snap_y_hi = line.hi;
        }
    }
    if (dragged == 0) {
        return false;
    }
    *edges = dragged;
    server->grab.snap_linked = true;
    server->grab.snap_moved = false;
    return true;
}

static bool snap_resize_eligible(const BiomeToplevel *toplevel) {
    return toplevel->placed && toplevel->snap.active() && !toplevel->fullscreen && !toplevel->minimized;
}

void snap_resize_motion(BiomeServer *server) {
    BiomeGrab &grab = server->grab;
    if (grab.toplevel->snap_linked_edges == 0 || !snap_resize_eligible(grab.toplevel)) {
        reset_cursor_mode(server); // re-snapped, maximized, ... mid-drag
        return;
    }
    wlr_output *output = toplevel_content_output(grab.toplevel);
    const wlr_box area = output_target_box(server, output);
    if (wlr_box_empty(&area)) {
        return;
    }
    const int x = std::clamp(snap_units_from_px(static_cast<int>(server->cursor->x - grab.x) - area.x, area.width),
        grab.snap_x_lo, grab.snap_x_hi);
    const int y = std::clamp(snap_units_from_px(static_cast<int>(server->cursor->y - grab.y) - area.y, area.height),
        grab.snap_y_lo, grab.snap_y_hi);
    BiomeToplevel *t;
    wl_list_for_each(t, &server->toplevels, link) {
        if (t->snap_linked_edges == 0) {
            continue;
        }
        if (!snap_resize_eligible(t)) {
            t->snap_linked_edges = 0;
            continue;
        }
        SnapSlot next = t->snap;
        for (uint32_t edge : {WLR_EDGE_LEFT, WLR_EDGE_RIGHT, WLR_EDGE_TOP, WLR_EDGE_BOTTOM}) {
            if (t->snap_linked_edges & edge) {
                next = snap_slot_with_edge(next, edge, edge & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT) ? x : y);
            }
        }
        if (next == t->snap) {
            continue;
        }
        const wlr_box target = snap_target_box(t, next, output);
        if (wlr_box_empty(&target)) {
            continue;
        }
        t->snap = next;
        grab.snap_moved = true;
        if (t->type == BiomeToplevelType::Xdg) {
            // Not apply_target_box: a slow client would never ack the newest
            // serial mid-drag. snap_resize_commit positions it instead.
            t->reposition_pending = false;
            t->reposition_center = false;
            toplevel_set_size(t, target.x, target.y, target.width, target.height);
        } else {
            apply_target_box(t, target);
            render_toplevel_decoration(t);
        }
    }
}

void snap_resize_commit(BiomeToplevel *toplevel) {
    if (toplevel->reposition_pending || !toplevel->server->grab.snap_moved || !snap_resize_eligible(toplevel)) {
        return;
    }
    const wlr_box target = snap_target_box(toplevel, toplevel->snap, toplevel_content_output(toplevel));
    if (wlr_box_empty(&target)) {
        return;
    }
    // The buffer may lag the target: keep the edge that isn't dragged in place.
    wlr_box geo;
    toplevel_get_geometry(toplevel, &geo);
    const int x = toplevel->snap_linked_edges & WLR_EDGE_LEFT ? target.x + target.width - geo.width : target.x;
    const int y = toplevel->snap_linked_edges & WLR_EDGE_TOP ? target.y + target.height - geo.height : target.y;
    toplevel_set_position(toplevel, x - decoration_border_width(toplevel, false),
        y - decoration_titlebar_height(toplevel, false));
}

void snap_resize_finish(BiomeServer *server) {
    if (!server->grab.snap_linked) {
        return;
    }
    server->grab.snap_linked = false;
    BiomeToplevel *t;
    wl_list_for_each(t, &server->toplevels, link) {
        if (t->snap_linked_edges == 0) {
            continue;
        }
        t->snap_linked_edges = 0;
        if (!server->grab.snap_moved || !snap_resize_eligible(t)) {
            continue;
        }
        const wlr_box target = snap_target_box(t, t->snap, toplevel_content_output(t));
        if (wlr_box_empty(&target)) {
            continue;
        }
        apply_target_box(t, target);
        if (t->type == BiomeToplevelType::Xdg) {
            t->reposition_pending_serial =
                wlr_xdg_toplevel_set_tiled(t->xdg_toplevel, snap_tiled_edges(t->snap));
        }
        render_toplevel_decoration(t);
    }
}

static SnapHit resolve_snap_hit(BiomeServer *server, wlr_output *output, double lx, double ly,
        std::vector<BiomeToplevel *> *out_toplevels = nullptr) {
    if (output == nullptr) {
        return {};
    }
    wlr_box out_box = {};
    wlr_output_layout_get_box(server->output_layout, output, &out_box);
    wlr_box area = output_target_box(server, output);
    std::vector<BiomeToplevel *> local_toplevels;
    std::vector<BiomeToplevel *> &toplevels = out_toplevels != nullptr ? *out_toplevels : local_toplevels;
    std::vector<SnapSceneWindow> windows;
    collect_snap_scene_windows(server, output, server->grab.toplevel, toplevels, windows);
    return snap_hit_at_point(out_box, area, windows, lx, ly);
}

static void snap_preview_show(BiomeServer *server, SnapTarget target, bool has_reflow, double lx, double ly) {
    wlr_output *output = wlr_output_layout_output_at(server->output_layout, lx, ly);
    if (output == nullptr) { // pointer left every output while dwelling
        return;
    }
    wlr_box area = output_target_box(server, output);
    if (wlr_box_empty(&area)) {
        return;
    }
    wlr_box box = target.maximize ? area : snap_frame_box(area, target.slot);
    server->snap.output = output;
    if (server->snap.preview == nullptr) {
        server->snap.preview = wlr_scene_buffer_create(server->layers.above, nullptr);
    }
    // Shares the Alt-Tab highlight's widget and theme rule.
    if (osd_outline_show(server, server->snap.preview, output, box)) {
        server->snap.preview_target = target;
        server->snap.preview_has_reflow = has_reflow;
        server->snap.preview_x = lx;
        server->snap.preview_y = ly;
    }
}

static int snap_dwell_fired(void *data) {
    auto *server = static_cast<BiomeServer *>(data);
    if (server->snap.pending.active()) {
        snap_preview_show(server, server->snap.pending, server->snap.pending_has_reflow,
            server->snap.pending_x, server->snap.pending_y);
    }
    return 0;
}

void snap_finish(BiomeServer *server) {
    if (server->snap.dwell_timer != nullptr) {
        wl_event_source_remove(server->snap.dwell_timer);
        server->snap.dwell_timer = nullptr;
    }
}

void snap_preview_hide(BiomeServer *server) {
    server->snap.pending = {};
    server->snap.pending_has_reflow = false;
    if (server->snap.dwell_timer != nullptr) {
        wl_event_source_timer_update(server->snap.dwell_timer, 0);
    }
    server->snap.preview_target = {};
    server->snap.preview_has_reflow = false;
    if (server->snap.preview != nullptr) {
        wlr_scene_node_set_enabled(&server->snap.preview->node, false);
    }
}

void snap_drag_motion(BiomeServer *server, double lx, double ly) {
    constexpr int kDwellMs = 350;
    constexpr double kJitter = 6; // pointer movement that restarts the dwell
    wlr_output *output = wlr_output_layout_output_at(server->output_layout, lx, ly);
    SnapHit hit = resolve_snap_hit(server, output, lx, ly);
    const bool has_reflow = !hit.reflow.empty();
    if (hit.target == server->snap.preview_target && hit.target.active() &&
            has_reflow == server->snap.preview_has_reflow && output == server->snap.output) {
        return;
    }
    double dx = lx - server->snap.anchor_x, dy = ly - server->snap.anchor_y;
    if (hit.target == server->snap.pending && hit.target.active() &&
            has_reflow == server->snap.pending_has_reflow && dx * dx + dy * dy <= kJitter * kJitter) {
        return;
    }
    snap_preview_hide(server);
    if (!hit.target.active()) {
        return;
    }
    server->snap.pending = hit.target;
    server->snap.pending_has_reflow = has_reflow;
    server->snap.anchor_x = server->snap.pending_x = lx;
    server->snap.anchor_y = server->snap.pending_y = ly;
    if (server->snap.dwell_timer == nullptr) {
        server->snap.dwell_timer = wl_event_loop_add_timer(wl_display_get_event_loop(server->display), snap_dwell_fired, server);
    }
    if (server->snap.dwell_timer != nullptr) {
        wl_event_source_timer_update(server->snap.dwell_timer, kDwellMs);
    }
}

void snap_drag_finish(BiomeServer *server) {
    SnapTarget target = server->snap.preview_target;
    bool has_reflow = server->snap.preview_has_reflow;
    double px = server->snap.preview_x, py = server->snap.preview_y;
    wlr_output *output = server->snap.output;
    snap_preview_hide(server);
    BiomeToplevel *toplevel = server->grab.toplevel;
    if (!target.active() || toplevel == nullptr || server->grab.mode != BiomeCursorMode::Move ||
            server->grab.from_menu) {
        return;
    }
    if (target.maximize) {
        set_toplevel_maximized(toplevel, true, output);
        return;
    }
    // Re-evaluate reflow against live toplevels so windows closed mid-dwell never dangle.
    if (has_reflow) {
        std::vector<BiomeToplevel *> scene_toplevels;
        SnapHit live = resolve_snap_hit(server, output, px, py, &scene_toplevels);
        if (live.target == target) {
            for (const SnapReflow &move : live.reflow) {
                set_toplevel_snapped_slot(scene_toplevels[move.window_index], move.slot, output);
            }
        }
    }
    set_toplevel_snapped_slot(toplevel, target.slot, output);
}

// Unlike maximize_box_on, the output's full box with no inset (a fullscreen
// frame has no border/titlebar - see toplevel_decorated), panels and all.
// Empty if `output` is nullptr.
static wlr_box fullscreen_box_on(BiomeServer *server, wlr_output *output) {
    wlr_box box = {};
    if (output != nullptr) {
        wlr_output_layout_get_box(server->output_layout, output, &box);
    }
    return box;
}

static wlr_box fullscreen_target_box(BiomeToplevel *toplevel) {
    return fullscreen_box_on(toplevel->server, toplevel_content_output(toplevel));
}

void set_toplevel_fullscreen(BiomeToplevel *toplevel, bool fullscreen, wlr_output *output) {
    if (toplevel->fullscreen == fullscreen) {
        return;
    }

    wlr_box old_geo;
    toplevel_get_geometry(toplevel, &old_geo);

    wlr_box target;
    if (fullscreen) {
        toplevel->fullscreen_restore_box.x =
            static_cast<int>(toplevel->scene_tree->node.x) + decoration_border_width(toplevel, toplevel->maximized);
        toplevel->fullscreen_restore_box.y =
            static_cast<int>(toplevel->scene_tree->node.y) + decoration_titlebar_height(toplevel, toplevel->maximized);
        toplevel->fullscreen_restore_box.width = old_geo.width;
        toplevel->fullscreen_restore_box.height = old_geo.height;

        target = output != nullptr ? fullscreen_box_on(toplevel->server, output) : wlr_box{};
        if (wlr_box_empty(&target)) {
            target = fullscreen_target_box(toplevel);
        }
        if (wlr_box_empty(&target)) {
            return;
        }
        // Flipped before the decoration_border_width/decoration_titlebar_height
        // calls below so they (via toplevel_decorated) already see the
        // borderless fullscreen state - node_x/node_y then land exactly on
        // target's top-left, with no border to offset for.
        toplevel->fullscreen = true;
        // Above every layer-shell layer (a fullscreen window must cover a
        // panel/dock sitting in the top layer) - see BiomeServer::layers'
        // declaration. Reparenting always lands as the topmost child of the
        // new parent (wlr_scene_node_reparent appends), so this also raises
        // the window above any other already-fullscreen toplevel.
        wlr_scene_node_reparent(&toplevel->scene_tree->node, toplevel->server->layers.fullscreen);
    } else {
        target = toplevel->fullscreen_restore_box;
        toplevel->fullscreen = false;
        wlr_scene_node_reparent(&toplevel->scene_tree->node, toplevel_layer(toplevel));
        // Fullscreened before map: no pre-fullscreen box was ever captured.
        if (wlr_box_empty(&target) && toplevel->maximized) {
            target = maximize_target_box(toplevel);
        }
    }

    apply_target_box(toplevel, target);
    unmanaged_update_layers(toplevel->server);

    if (toplevel->type == BiomeToplevelType::Xdg) {
        // See the maximized case's comment above.
        toplevel->reposition_pending_serial = wlr_xdg_toplevel_set_fullscreen(toplevel->xdg_toplevel, fullscreen);
    } else {
        wlr_xwayland_surface_set_fullscreen(toplevel->xwayland_surface, fullscreen);
    }
    render_toplevel_decoration(toplevel);
    foreign_toplevel_sync_state(toplevel);
}

void toplevel_configure_premap(BiomeToplevel *toplevel) {
    BiomeServer *server = toplevel->server;
    wlr_xdg_toplevel *xdg = toplevel->xdg_toplevel;
    wlr_output *output = initial_placement_output(toplevel);

    toplevel->fullscreen = false;
    toplevel->maximized = false;
    wlr_box target = {};
    if (xdg->requested.fullscreen) {
        wlr_output *fs_output = xdg->requested.fullscreen_output;
        if (fs_output == nullptr || wlr_output_layout_get(server->output_layout, fs_output) == nullptr) {
            fs_output = output;
        }
        target = fullscreen_box_on(server, fs_output);
        toplevel->fullscreen = !wlr_box_empty(&target);
    }
    if (xdg->requested.maximized) {
        wlr_box box = maximize_box_on(toplevel, output);
        toplevel->maximized = !wlr_box_empty(&box);
        if (!toplevel->fullscreen) {
            target = box;
        }
    }
    // Never had a floating size; unmaximize lets the client pick one.
    toplevel->restore_box = {};
    toplevel->fullscreen_restore_box = {};

    wlr_scene_node_reparent(&toplevel->scene_tree->node,
        toplevel->fullscreen ? server->layers.fullscreen : toplevel_layer(toplevel));
    wlr_scene_node_set_position(&toplevel->content_tree->node,
        decoration_border_width(toplevel, toplevel->maximized),
        decoration_titlebar_height(toplevel, toplevel->maximized));

    wlr_xdg_toplevel_set_wm_capabilities(xdg,
        WLR_XDG_TOPLEVEL_WM_CAPABILITIES_WINDOW_MENU | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE |
            WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE);
    wlr_box bounds = maximize_box_on(toplevel, output);
    wlr_xdg_toplevel_set_bounds(xdg, std::max(bounds.width, 0), std::max(bounds.height, 0));
    wlr_xdg_toplevel_set_maximized(xdg, toplevel->maximized);
    wlr_xdg_toplevel_set_fullscreen(xdg, toplevel->fullscreen);
    toplevel->premap_serial = wlr_xdg_toplevel_set_size(xdg, target.width, target.height);
    toplevel->premap_target = target;
    toplevel->premap_pending = !wlr_box_empty(&target);
}

void toplevel_center_on_output(BiomeToplevel *toplevel) {
    wlr_box geo;
    toplevel_get_geometry(toplevel, &geo);
    wlr_box target = output_target_box(toplevel->server, toplevel_content_output(toplevel));
    if (wlr_box_empty(&target)) {
        return;
    }
    int vis_x = target.x + (target.width - geo.width) / 2;
    int vis_y = target.y + (target.height - geo.height) / 2;
    clamp_content_into_box(toplevel, target, geo.width, geo.height, &vis_x, &vis_y);
    toplevel_set_position(toplevel,
        vis_x - decoration_border_width(toplevel, toplevel->maximized),
        vis_y - decoration_titlebar_height(toplevel, toplevel->maximized));
}

// The enabled output nearest (cx, cy), or nullptr if none is enabled.
static wlr_output *nearest_output(BiomeServer *server, double cx, double cy) {
    double x, y;
    wlr_output_layout_closest_point(server->output_layout, nullptr, cx, cy, &x, &y);
    return wlr_output_layout_output_at(server->output_layout, x, y);
}

// If the decorated frame around `content` (a visible-content box) overlaps no
// output, clamps it into the output nearest its center. Returns whether it moved.
static bool rescue_content_box(BiomeToplevel *toplevel, wlr_box *content, bool maximized_metrics) {
    BiomeServer *server = toplevel->server;
    int left = decoration_border_width(toplevel, maximized_metrics);
    int top = decoration_titlebar_height(toplevel, maximized_metrics);
    wlr_box frame = {
        content->x - left,
        content->y - top,
        left + content->width + decoration_border_right_width(toplevel, maximized_metrics),
        top + content->height + decoration_border_bottom_height(toplevel, maximized_metrics),
    };
    if (output_with_largest_overlap(server, frame) != nullptr) {
        return false;
    }
    wlr_box target = output_target_box(server, nearest_output(server, frame.x + frame.width / 2.0,
                                                              frame.y + frame.height / 2.0));
    if (wlr_box_empty(&target)) {
        return false;
    }
    clamp_content_into_box(toplevel, target, content->width, content->height, &content->x, &content->y);
    return true;
}

void toplevels_relocate_for_layout(BiomeServer *server) {
    BiomeToplevel *toplevel;
    wl_list_for_each(toplevel, &server->toplevels, link) {
        if (!toplevel->placed) {
            continue;
        }
        wlr_box geo;
        toplevel_get_geometry(toplevel, &geo);
        int left = decoration_border_width(toplevel, toplevel->maximized);
        int top = decoration_titlebar_height(toplevel, toplevel->maximized);
        wlr_box content = {static_cast<int>(toplevel->scene_tree->node.x) + left,
                           static_cast<int>(toplevel->scene_tree->node.y) + top, geo.width, geo.height};

        bool changed = rescue_content_box(toplevel, &content, toplevel->maximized);
        if (changed) {
            toplevel_set_position(toplevel, content.x - left, content.y - top);
            toplevel_sync_position(toplevel, content.x, content.y);
        }
        if (toplevel->maximized || toplevel->snap.active()) {
            rescue_content_box(toplevel, &toplevel->restore_box, false);
        }
        if (toplevel->fullscreen) {
            rescue_content_box(toplevel, &toplevel->fullscreen_restore_box, false);
        }

        // Fullscreen wins over maximized, as in set_toplevel_fullscreen.
        wlr_box target = {};
        if (toplevel->fullscreen) {
            target = fullscreen_target_box(toplevel);
        } else if (toplevel->maximized) {
            target = maximize_target_box(toplevel);
        } else if (toplevel->snap.active()) {
            target = snap_target_box(toplevel, toplevel->snap, toplevel_content_output(toplevel));
        }
        // Compare against the last requested size/position, not the committed one: a configure
        // still unacked (e.g. a transient usable_area dip) would otherwise make the revert a no-op.
        wlr_box current = {content.x, content.y, geo.width, geo.height};
        if (toplevel->type == BiomeToplevelType::Xdg) {
            if (toplevel->xdg_toplevel->scheduled.width > 0 && toplevel->xdg_toplevel->scheduled.height > 0) {
                current.width = toplevel->xdg_toplevel->scheduled.width;
                current.height = toplevel->xdg_toplevel->scheduled.height;
            }
            if (toplevel->reposition_pending) {
                current.x = toplevel->reposition_pending_x + left;
                current.y = toplevel->reposition_pending_y + top;
            }
        }
        if (!wlr_box_empty(&target) && !wlr_box_equal(&target, &current)) {
            apply_target_box(toplevel, target);
            if (toplevel->type == BiomeToplevelType::Xdg) {
                if (toplevel->fullscreen) {
                    toplevel->reposition_pending_serial = wlr_xdg_toplevel_set_fullscreen(toplevel->xdg_toplevel, true);
                } else if (toplevel->maximized) {
                    toplevel->reposition_pending_serial = wlr_xdg_toplevel_set_maximized(toplevel->xdg_toplevel, true);
                } else {
                    // Re-sends the same tiled state; the configure carries the new size.
                    toplevel->reposition_pending_serial = wlr_xdg_toplevel_set_tiled(
                        toplevel->xdg_toplevel, snap_tiled_edges(toplevel->snap));
                }
            }
            render_toplevel_decoration(toplevel);
            changed = true;
        }

        if (changed && toplevel == server->grab.toplevel) {
            reset_cursor_mode(server);
        }
        toplevel_align_to_pixels(toplevel);
        // Unmoved windows can still gain/lose an output that moved or toggled.
        foreign_toplevel_update_outputs(toplevel);
    }
}

void toplevels_home_begin(BiomeServer *server, wlr_output *leaving) {
    if (leaving->name == nullptr) {
        return;
    }
    wlr_box out_box = {};
    wlr_output_layout_get_box(server->output_layout, leaving, &out_box);
    BiomeToplevel *toplevel;
    wl_list_for_each(toplevel, &server->toplevels, link) {
        if (!toplevel->placed) {
            continue;
        }
        double x = toplevel->scene_tree->node.x, y = toplevel->scene_tree->node.y;
        wlr_box geo;
        toplevel_get_geometry(toplevel, &geo);
        wlr_box frame = {static_cast<int>(x), static_cast<int>(y), geo.width, geo.height};
        if (output_with_largest_overlap(server, frame) != leaving) {
            continue;
        }
        snprintf(toplevel->home_output, sizeof(toplevel->home_output), "%s", leaving->name);
        toplevel->home_dx = static_cast<int>(x) - out_box.x;
        toplevel->home_dy = static_cast<int>(y) - out_box.y;
        toplevel->home_pending = true;
        toplevel->home_rescued_x = static_cast<int>(x); // until `end` records the pull
        toplevel->home_rescued_y = static_cast<int>(y);
    }
}

void toplevels_home_end(BiomeServer *server) {
    BiomeToplevel *toplevel;
    wl_list_for_each(toplevel, &server->toplevels, link) {
        if (toplevel->home_pending) {
            toplevel->home_rescued_x = static_cast<int>(toplevel->scene_tree->node.x);
            toplevel->home_rescued_y = static_cast<int>(toplevel->scene_tree->node.y);
        }
    }
}

void toplevels_home_restore(BiomeServer *server, wlr_output *returned) {
    if (returned->name == nullptr) {
        return;
    }
    wlr_box out_box = {};
    wlr_output_layout_get_box(server->output_layout, returned, &out_box);
    if (wlr_box_empty(&out_box)) {
        return;
    }
    BiomeToplevel *toplevel;
    wl_list_for_each(toplevel, &server->toplevels, link) {
        if (!toplevel->home_pending || strcmp(toplevel->home_output, returned->name) != 0) {
            continue;
        }
        toplevel->home_pending = false;
        if (static_cast<int>(toplevel->scene_tree->node.x) != toplevel->home_rescued_x ||
            static_cast<int>(toplevel->scene_tree->node.y) != toplevel->home_rescued_y) {
            continue;
        }
        toplevel_set_position(toplevel, out_box.x + toplevel->home_dx, out_box.y + toplevel->home_dy);
    }
}

wlr_scene_tree *toplevel_layer(const BiomeToplevel *toplevel) {
    return toplevel->always_on_top ? toplevel->server->layers.above : toplevel->server->layers.toplevels;
}

void set_toplevel_always_on_top(BiomeToplevel *toplevel, bool always_on_top) {
    if (toplevel->always_on_top == always_on_top) {
        return;
    }
    toplevel->always_on_top = always_on_top;
    // A fullscreen window stays in layers.fullscreen; the flag applies on restore.
    if (!toplevel->fullscreen) {
        wlr_scene_node_reparent(&toplevel->scene_tree->node, toplevel_layer(toplevel));
        unmanaged_update_layers(toplevel->server);
    }
}

void set_toplevel_minimized(BiomeToplevel *toplevel, bool minimized) {
    if (toplevel->minimized == minimized) {
        return;
    }
    toplevel->minimized = minimized;
    update_toplevel_visibility(toplevel);
    foreign_toplevel_sync_state(toplevel);

    BiomeServer *server = toplevel->server;
    if (minimized) {
        if (server->seat->keyboard_state.focused_surface == toplevel_surface(toplevel)) {
            wlr_seat_pointer_clear_focus(server->seat);
            focus_topmost_on_active_workspace(server);
        }
    } else {
        focus_toplevel(toplevel);
    }

    // xdg-shell has no "minimized" configure state to ack, unlike
    // maximize/fullscreen - it's a one-way client request. Xwayland does
    // track it.
    if (toplevel->type == BiomeToplevelType::Xwayland) {
        wlr_xwayland_surface_set_minimized(toplevel->xwayland_surface, minimized);
    }
}

void toplevel_update_icon(BiomeToplevel *toplevel) {
    if (toplevel->type == BiomeToplevelType::Xdg) {
        const char *app_id = toplevel->xdg_toplevel->app_id;
        toplevel->icon = resolve_app_id_icon(app_id != nullptr ? app_id : "");
    } else {
        const char *wm_class = toplevel->xwayland_surface->class_;
        xcb_ewmh_connection_t *ewmh =
            toplevel->server->xwayland.ewmh_ready ? &toplevel->server->xwayland.ewmh : nullptr;
        toplevel->icon = resolve_xwayland_icon(
            ewmh, toplevel->xwayland_surface->window_id, wm_class != nullptr ? wm_class : "");
        xwayland_wake(toplevel->server); // that read was blocking
    }
    toplevel->icon_resolved = true;
    toplevel->icon_serial++;
    render_toplevel_decoration(toplevel);
    switcher_refresh(toplevel->server);
}

void toplevels_reload_icons(BiomeServer *server) {
    clear_app_icon_cache();
    BiomeToplevel *toplevel;
    wl_list_for_each(toplevel, &server->toplevels, link) {
        toplevel_update_icon(toplevel);
    }
}

// Shared between xdg-shell and Xwayland: called once the underlying
// wlr_surface is ready to be shown on screen.
void toplevel_map(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, map);

    if (!toplevel->icon_resolved) {
        toplevel_update_icon(toplevel);
    }

    place_new_toplevel(toplevel);
    update_toplevel_visibility(toplevel); // unmap disabled it; placement can bail with no outputs

    // Normally a no-op: toplevel_configure_premap already applied these. Only
    // acts if the client mapped without acking that configure, or its
    // output went away (see place_premap_toplevel).
    if (toplevel->type == BiomeToplevelType::Xdg) {
        if (toplevel->xdg_toplevel->requested.fullscreen) {
            set_toplevel_fullscreen(toplevel, true);
        } else if (toplevel->xdg_toplevel->requested.maximized) {
            set_toplevel_maximized(toplevel, true);
        }
    } else {
        xwayland_toplevel_mapped(toplevel);
    }

    render_toplevel_decoration(toplevel);
    wl_list_insert(&toplevel->server->toplevels, &toplevel->link);
    if (toplevel->urgent) { // X11 urgency hint set before map
        ext_workspace_sync_state(toplevel->server);
    }
    foreign_toplevel_create(toplevel);
    if (!toplevel_is_splash(toplevel)) {
        // A dialog placed on another workspace is invisible; don't hand it the keyboard.
        if (toplevel->workspace == toplevel->server->active_workspace && !toplevel->minimized) {
            focus_toplevel(toplevel);
        } else {
            set_toplevel_urgent(toplevel, true);
        }
    }
}

void toplevel_unmap(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, unmap);
    BiomeServer *server = toplevel->server;

    toplevel_forget(toplevel);
    if (toplevel->type == BiomeToplevelType::Xwayland) {
        xwayland_toplevel_cancel_reads(toplevel);
    }

    bool was_focused = server->seat->keyboard_state.focused_surface == toplevel_surface(toplevel);

    // Unlink before foreign_toplevel_destroy(): it synchronously fires
    // window_workspaces_changed, and org.biome.Workspaces' handler
    // (ipc/workspace_bridge.cpp) recomputes its snapshot by walking
    // server->toplevels right then - with the old order, this toplevel was
    // still linked in for that walk, so a closed window kept counting
    // against its workspace until some unrelated later event recomputed a
    // fresh (correct) snapshot.
    wl_list_remove(&toplevel->link);
    // The surface may map again (xdg null-buffer unmap, X11 withdraw). Until then:
    // hide the frame, take it out of the switcher/menu, and (xdg, now uninitialized)
    // send no configures.
    toplevel->placed = false;
    toplevel->decoration_rendered_once = false;
    toplevel->icon.reset();
    toplevel->icon_resolved = false;
    wlr_scene_node_set_enabled(&toplevel->scene_tree->node, false);
    foreign_toplevel_destroy(toplevel);
    // A remap is a fresh window.
    if (toplevel->fullscreen) {
        toplevel->fullscreen = false;
        wlr_scene_node_reparent(&toplevel->scene_tree->node, toplevel_layer(toplevel));
        unmanaged_update_layers(server);
    }
    toplevel->maximized = false;
    toplevel->snap = {};
    toplevel->snap_linked_edges = 0;
    toplevel->minimized = false;
    toplevel->reposition_pending = false;
    toplevel->reposition_center = false;
    toplevel->premap_pending = false;
    if (toplevel->content_tree != nullptr) {
        wlr_scene_node_set_position(&toplevel->content_tree->node,
            decoration_border_width(toplevel, false), decoration_titlebar_height(toplevel, false));
    }
    if (toplevel->urgent) {
        toplevel->urgent = false;
        ext_workspace_sync_state(server);
    }

    if (was_focused) {
        wlr_seat_pointer_clear_focus(server->seat);
        focus_topmost_on_active_workspace(server);
    }
}

void toplevel_forget(BiomeToplevel *toplevel) {
    BiomeServer *server = toplevel->server;
    toplevel->snap_linked_edges = 0; // it may no longer be configured
    if (toplevel == server->grab.toplevel) {
        reset_cursor_mode(server);
    }
    if (server->pointer.last_click_toplevel == toplevel) {
        server->pointer.last_click_toplevel = nullptr;
    }
    if (server->activated_toplevel == toplevel) {
        server->activated_toplevel = nullptr;
    }
    clear_decoration_tracking(server, toplevel); // the maximize-hold timer bails on a null pressed
    switcher_remove_toplevel(server, toplevel);
    window_menu_remove_toplevel(server, toplevel);
}

BiomeToplevel *toplevel_create(BiomeServer *server, BiomeToplevelType type) {
    auto *toplevel = new BiomeToplevel;
    toplevel->server = server;
    toplevel->type = type;
    return toplevel;
}

void toplevel_destroy_common(BiomeToplevel *toplevel) {
    toplevel_forget(toplevel);
    destroy_toplevel_decoration(toplevel); // before scene_tree: unhooks a decoration strip signal
    wlr_scene_node_destroy(&toplevel->scene_tree->node); // also frees content_tree and the decoration buffer
    delete toplevel;
}

const char *toplevel_title(const BiomeToplevel *toplevel) {
    return toplevel->type == BiomeToplevelType::Xdg ? toplevel->xdg_toplevel->title : toplevel->xwayland_surface->title;
}

const char *toplevel_app_id(const BiomeToplevel *toplevel) {
    return toplevel->type == BiomeToplevelType::Xdg ? toplevel->xdg_toplevel->app_id : toplevel->xwayland_surface->class_;
}

// Shared between xdg-shell and Xwayland: both signal this with irrelevant
// (or no) event data, so the handler is identical either way. A client
// requests this to begin an interactive move, typically from its own CSD.
void toplevel_request_move(wl_listener *listener, void *data) {
    (void)data;
    BiomeToplevel *toplevel = wl_container_of(listener, toplevel, request_move);
    begin_interactive(toplevel, BiomeCursorMode::Move, 0, true);
}

wlr_scene_node *scene_node_at(BiomeServer *server, double lx, double ly, double *sx, double *sy) {
    return wlr_scene_node_at(&server->scene->tree.node, lx, ly, sx, sy);
}

BiomeToplevel *desktop_toplevel_at_node(wlr_scene_node *node, wlr_surface **surface) {
    if (node == nullptr || node->type != WLR_SCENE_NODE_BUFFER) {
        return nullptr;
    }
    wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);
    wlr_scene_surface *scene_surface = wlr_scene_surface_try_from_buffer(scene_buffer);
    if (!scene_surface) {
        return nullptr;
    }

    *surface = scene_surface->surface;

    // A popup off a real toplevel nests inside that toplevel's content_tree,
    // whose scene node never gets node.data set (unlike the toplevel's own) -
    // without this check the walk-up below would sail past it and
    // misattribute the click/hover to the toplevel it's nested in.
    wlr_xdg_surface *xdg_surface =
        wlr_xdg_surface_try_from_wlr_surface(wlr_surface_get_root_surface(*surface));
    if (xdg_surface != nullptr && xdg_surface->role == WLR_XDG_SURFACE_ROLE_POPUP) {
        return nullptr;
    }

    // Find the BiomeToplevel at the root of this surface tree - the only
    // node with its data field set. (Override-redirect Xwayland surfaces
    // never set this, so clicking one yields toplevel == nullptr; pointer
    // events still reach it via *surface, it just isn't managed by us.)
    wlr_scene_tree *tree = node->parent;
    while (tree != nullptr && tree->node.data == nullptr) {
        tree = tree->node.parent;
    }
    return tree ? static_cast<BiomeToplevel *>(tree->node.data) : nullptr;
}

BiomeToplevel *desktop_toplevel_at(
        BiomeServer *server, double lx, double ly,
        wlr_surface **surface, double *sx, double *sy) {
    wlr_scene_node *node = scene_node_at(server, lx, ly, sx, sy);
    return desktop_toplevel_at_node(node, surface);
}
