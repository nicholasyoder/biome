// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/tablet.h"

#include "core/cursor.h"
#include "core/keybindings.h"
#include "core/touch.h"
#include "core/touch_map.h"
#include "desktop/decoration_bridge.h"
#include "desktop/idle.h"
#include "desktop/toplevel.h"
#include "desktop/window_menu.h"

extern "C" {
#include <wlr/backend/libinput.h> // no C++ linkage guards of its own
}

#include <algorithm>
#include <cmath>
#include <ctime>
#include <linux/input-event-codes.h>
#include <string>
#include <type_traits>
#include <vector>

struct BiomeTablet {
    wl_list link = {};
    BiomeServer *server = nullptr;
    wlr_tablet *wlr = nullptr;
    wlr_tablet_v2_tablet *v2 = nullptr;
    wl_listener destroy = {};
    std::string mapped_to; // for logging changes
};
static_assert(std::is_standard_layout_v<BiomeTablet>);

// Who gets a press, from the first tip/button down until all are up.
enum class ToolContact {
    None,
    Native,
    Pointer,
    Dropped,
};

struct BiomeTabletTool {
    wl_list link = {};
    BiomeServer *server = nullptr;
    wlr_tablet_tool *wlr = nullptr;
    wlr_tablet_v2_tablet_tool *v2 = nullptr; // null: a type tablet-v2 lacks (totem)
    BiomeTablet *tablet = nullptr; // last used on
    wl_listener destroy = {};
    wl_listener set_cursor = {};
    ToolContact contact = ToolContact::None;
    std::vector<uint32_t> held; // BTN_TOUCH is the tip
    double origin_x = 0, origin_y = 0; // layout origin of the focused surface
    double tilt_x = 0, tilt_y = 0;
};
static_assert(std::is_standard_layout_v<BiomeTabletTool>);

struct BiomeTabletPad {
    wl_list link = {};
    BiomeServer *server = nullptr;
    wlr_tablet_pad *wlr = nullptr;
    wlr_tablet_v2_tablet_pad *v2 = nullptr;
    BiomeTablet *tablet = nullptr;
    wlr_surface *surface = nullptr;
    wl_listener destroy = {};
    wl_listener attach = {};
    wl_listener button = {};
    wl_listener ring = {};
    wl_listener strip = {};
    wl_listener surface_destroy = {};
};
static_assert(std::is_standard_layout_v<BiomeTabletPad>);

static void add_listener(wl_listener *l, wl_signal *sig, wl_notify_func_t fn) {
    l->notify = fn;
    wl_signal_add(sig, l);
}

static uint32_t now_msec() {
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint32_t>(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

// --- Pads: focus follows the keyboard's ---

static void pad_set_focus(BiomeTabletPad *pad, wlr_surface *surface) {
    if (surface != nullptr && (pad->tablet == nullptr || pad->tablet->v2 == nullptr ||
            !wlr_surface_accepts_tablet_v2(surface, pad->tablet->v2))) {
        surface = nullptr;
    }
    if (surface == pad->surface) {
        return;
    }
    if (pad->surface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_leave(pad->v2, pad->surface);
        wl_list_remove(&pad->surface_destroy.link);
    }
    pad->surface = surface;
    if (surface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_enter(pad->v2, pad->tablet->v2, surface);
        add_listener(&pad->surface_destroy, &surface->events.destroy, [](wl_listener *listener, void *) {
            BiomeTabletPad *pad = wl_container_of(listener, pad, surface_destroy);
            pad_set_focus(pad, nullptr);
        });
    }
}

static void pad_attach(BiomeTabletPad *pad, BiomeTablet *tablet) {
    if (pad->tablet == tablet) {
        return;
    }
    pad_set_focus(pad, nullptr);
    pad->tablet = tablet;
    if (tablet != nullptr) {
        wlr_log(WLR_INFO, "Tablet pad '%s' belongs to '%s'", pad->wlr->base.name, tablet->wlr->base.name);
        pad_set_focus(pad, pad->server->seat->keyboard_state.focused_surface);
    }
}

static bool same_device_group(wlr_input_device *a, wlr_input_device *b) {
    return wlr_input_device_is_libinput(a) && wlr_input_device_is_libinput(b) &&
        libinput_device_get_device_group(wlr_libinput_get_device_handle(a)) ==
        libinput_device_get_device_group(wlr_libinput_get_device_handle(b));
}

static void pad_handle_attach(wl_listener *listener, void *data) {
    BiomeTabletPad *pad = wl_container_of(listener, pad, attach);
    auto *tool = static_cast<BiomeTabletTool *>(static_cast<wlr_tablet_tool *>(data)->data);
    if (tool != nullptr && tool->tablet != nullptr) {
        pad_attach(pad, tool->tablet);
    }
}

static void pad_handle_button(wl_listener *listener, void *data) {
    BiomeTabletPad *pad = wl_container_of(listener, pad, button);
    auto *event = static_cast<wlr_tablet_pad_button_event *>(data);
    idle_notify_activity(pad->server);
    if (pad->surface == nullptr) {
        return;
    }
    wlr_tablet_v2_tablet_pad_notify_mode(pad->v2, event->group, event->mode, event->time_msec);
    wlr_tablet_v2_tablet_pad_notify_button(pad->v2, event->button, event->time_msec,
        event->state == WLR_BUTTON_PRESSED ? ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED
                                           : ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED);
}

static void pad_handle_ring(wl_listener *listener, void *data) {
    BiomeTabletPad *pad = wl_container_of(listener, pad, ring);
    auto *event = static_cast<wlr_tablet_pad_ring_event *>(data);
    idle_notify_activity(pad->server);
    if (pad->surface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_ring(pad->v2, event->ring, event->position,
            event->source == WLR_TABLET_PAD_RING_SOURCE_FINGER, event->time_msec);
    }
}

static void pad_handle_strip(wl_listener *listener, void *data) {
    BiomeTabletPad *pad = wl_container_of(listener, pad, strip);
    auto *event = static_cast<wlr_tablet_pad_strip_event *>(data);
    idle_notify_activity(pad->server);
    if (pad->surface != nullptr) {
        wlr_tablet_v2_tablet_pad_notify_strip(pad->v2, event->strip, event->position,
            event->source == WLR_TABLET_PAD_STRIP_SOURCE_FINGER, event->time_msec);
    }
}

static void pad_handle_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeTabletPad *pad = wl_container_of(listener, pad, destroy);
    // pad->v2 is already freed: wlroots listened first.
    if (pad->surface != nullptr) {
        wl_list_remove(&pad->surface_destroy.link);
    }
    wl_list_remove(&pad->attach.link);
    wl_list_remove(&pad->button.link);
    wl_list_remove(&pad->ring.link);
    wl_list_remove(&pad->strip.link);
    wl_list_remove(&pad->destroy.link);
    wl_list_remove(&pad->link);
    delete pad;
}

void tablet_new_pad(BiomeServer *server, wlr_input_device *device) {
    wlr_tablet_v2_tablet_pad *v2 = wlr_tablet_pad_create(server->tablet.manager, server->seat, device);
    if (v2 == nullptr) {
        return;
    }
    auto *pad = new BiomeTabletPad();
    pad->server = server;
    pad->wlr = wlr_tablet_pad_from_input_device(device);
    pad->v2 = v2;
    add_listener(&pad->destroy, &device->events.destroy, pad_handle_destroy);
    add_listener(&pad->attach, &pad->wlr->events.attach_tablet, pad_handle_attach);
    add_listener(&pad->button, &pad->wlr->events.button, pad_handle_button);
    add_listener(&pad->ring, &pad->wlr->events.ring, pad_handle_ring);
    add_listener(&pad->strip, &pad->wlr->events.strip, pad_handle_strip);
    wl_list_insert(&server->tablet.pads, &pad->link);
    BiomeTablet *tablet;
    wl_list_for_each(tablet, &server->tablet.devices, link) {
        if (same_device_group(device, &tablet->wlr->base)) {
            pad_attach(pad, tablet);
            break;
        }
    }
}

static void tablet_handle_keyboard_focus(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeTabletState, focus_change);
    auto *event = static_cast<wlr_seat_keyboard_focus_change_event *>(data);
    BiomeTabletPad *pad;
    wl_list_for_each(pad, &server->tablet.pads, link) {
        pad_set_focus(pad, event->new_surface);
    }
}

// --- Tablets ---

// libinput offers calibration only for tablets that are also a display.
static bool is_display_tablet(wlr_input_device *device) {
    return wlr_input_device_is_libinput(device) &&
        libinput_device_config_calibration_has_matrix(wlr_libinput_get_device_handle(device)) != 0;
}

// A display tablet drives its own panel; an opaque one spans the whole layout,
// unmapped so that wlr_cursor doesn't apply the output's rotation to it.
static void map_tablet(BiomeTablet *tablet) {
    BiomeServer *server = tablet->server;
    wlr_input_device *device = &tablet->wlr->base;
    wlr_output *target = nullptr;
    if (is_display_tablet(device)) {
        std::vector<TouchOutputCandidate> candidates;
        std::vector<wlr_output *> outputs;
        touch_map_candidates(server, &candidates, &outputs);
        int i = touch_pick_output(candidates, libinput_device_get_output_name(wlr_libinput_get_device_handle(device)),
            tablet->wlr->width_mm, tablet->wlr->height_mm);
        target = i >= 0 ? outputs[i] : nullptr;
    }
    wlr_cursor_map_input_to_output(server->cursor, device, target);
    const std::string name = target != nullptr ? target->name : "the whole layout";
    if (name != tablet->mapped_to) {
        tablet->mapped_to = name;
        wlr_log(WLR_INFO, "Tablet '%s' (%.0fx%.0f mm) mapped to %s", device->name, tablet->wlr->width_mm,
            tablet->wlr->height_mm, name.c_str());
    }
}

// wlroots keeps a stale mapping when its output goes.
static void tablet_handle_layout_change(wl_listener *listener, void *data) {
    (void)data;
    BiomeServer *server = biome_server_from(listener, BiomeTabletState, layout_change);
    BiomeTablet *tablet;
    wl_list_for_each(tablet, &server->tablet.devices, link) {
        map_tablet(tablet);
    }
}

static void tablet_handle_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeTablet *tablet = wl_container_of(listener, tablet, destroy);
    BiomeServer *server = tablet->server;
    tablet->v2 = nullptr; // already freed: wlroots listened first
    BiomeTabletPad *pad;
    wl_list_for_each(pad, &server->tablet.pads, link) {
        if (pad->tablet == tablet) {
            pad_attach(pad, nullptr);
        }
    }
    BiomeTabletTool *tool;
    wl_list_for_each(tool, &server->tablet.tools, link) {
        if (tool->tablet == tablet) {
            tool->tablet = nullptr;
        }
    }
    wl_list_remove(&tablet->destroy.link);
    wl_list_remove(&tablet->link);
    delete tablet;
}

void tablet_new_device(BiomeServer *server, wlr_input_device *device) {
    auto *tablet = new BiomeTablet();
    tablet->server = server;
    tablet->wlr = wlr_tablet_from_input_device(device);
    tablet->wlr->data = tablet;
    tablet->v2 = wlr_tablet_create(server->tablet.manager, server->seat, device);
    add_listener(&tablet->destroy, &device->events.destroy, tablet_handle_destroy);
    wl_list_insert(&server->tablet.devices, &tablet->link);
    wlr_cursor_attach_input_device(server->cursor, device);
    map_tablet(tablet);
    BiomeTabletPad *pad;
    wl_list_for_each(pad, &server->tablet.pads, link) {
        if (same_device_group(device, &pad->wlr->base)) {
            pad_attach(pad, tablet);
        }
    }
}

// --- Tools ---

bool tablet_may_set_cursor(BiomeServer *server, wlr_tablet_v2_tablet_tool *tool, wlr_seat_client *seat_client) {
    return tool != nullptr && tool->focused_surface != nullptr &&
        wl_resource_get_client(tool->focused_surface->resource) == seat_client->client &&
        server->grab.mode == BiomeCursorMode::Passthrough && !window_menu_active(server);
}

static void tool_handle_set_cursor(wl_listener *listener, void *data) {
    BiomeTabletTool *tool = wl_container_of(listener, tool, set_cursor);
    auto *event = static_cast<wlr_tablet_v2_event_cursor *>(data);
    BiomeServer *server = tool->server;
    if (tablet_may_set_cursor(server, tool->v2, event->seat_client)) {
        server->pointer.xcursor_name[0] = '\0';
        wlr_cursor_set_surface(server->cursor, event->surface, event->hotspot_x, event->hotspot_y);
    }
}

static uint32_t emulated_button(uint32_t button) {
    switch (button) {
    case BTN_TOUCH: return BTN_LEFT;
    case BTN_STYLUS: return BTN_RIGHT;
    case BTN_STYLUS2: return BTN_MIDDLE;
    default: return button; // tablet mice send real ones
    }
}

static void emulate_button(BiomeServer *server, uint32_t time, uint32_t button, bool pressed) {
    cursor_emulate_button(server, time, emulated_button(button), pressed);
    wlr_seat_pointer_notify_frame(server->seat);
}

// Lifts emulated buttons without that counting as a click on a titlebar button.
static void cancel_emulated(BiomeTabletTool *tool) {
    set_decoration_pressed(tool->server, nullptr, biome_decoration::Region::None);
    for (uint32_t button : tool->held) {
        emulate_button(tool->server, now_msec(), button, false);
    }
}

static void end_tool_grab(BiomeTabletTool *tool) {
    BiomeServer *server = tool->server;
    if (server->tablet.grab_tool != tool) {
        return;
    }
    server->tablet.grab_tool = nullptr;
    if (server->grab.mode != BiomeCursorMode::Passthrough) {
        snap_drag_finish(server);
        reset_cursor_mode(server);
    }
}

static void tool_handle_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeTabletTool *tool = wl_container_of(listener, tool, destroy);
    BiomeServer *server = tool->server;
    tool->v2 = nullptr; // already freed: wlroots listened first
    tool->wlr->data = nullptr;
    end_tool_grab(tool);
    if (tool->contact == ToolContact::Pointer) {
        cancel_emulated(tool);
    }
    wl_list_remove(&tool->set_cursor.link);
    wl_list_remove(&tool->destroy.link);
    wl_list_remove(&tool->link);
    delete tool;
}

static BiomeTabletTool *tool_for(BiomeServer *server, wlr_tablet_tool *wlr, wlr_tablet *tablet) {
    auto *tool = static_cast<BiomeTabletTool *>(wlr->data);
    if (tool == nullptr) {
        tool = new BiomeTabletTool();
        tool->server = server;
        tool->wlr = wlr;
        tool->v2 = wlr_tablet_tool_create(server->tablet.manager, server->seat, wlr);
        wlr->data = tool;
        add_listener(&tool->destroy, &wlr->events.destroy, tool_handle_destroy);
        wl_list_init(&tool->set_cursor.link);
        if (tool->v2 != nullptr) {
            add_listener(&tool->set_cursor, &tool->v2->events.set_cursor, tool_handle_set_cursor);
        }
        wl_list_insert(&server->tablet.tools, &tool->link);
    }
    tool->tablet = static_cast<BiomeTablet *>(tablet->data);
    return tool;
}

// Compositor UI and grabs work in pointer terms, so they get emulation.
static bool compositor_owns_input(BiomeServer *server) {
    return window_menu_active(server) || server->grab.from_menu || server->touch.identifying != nullptr ||
        server->grab.mode != BiomeCursorMode::Passthrough || server->seat->drag != nullptr;
}

// Follows the cursor to the surface under it (tablet-v2 if its client binds
// it, else pointer emulation), or stays with whatever holds the press.
static void route_motion(BiomeTabletTool *tool, uint32_t time) {
    BiomeServer *server = tool->server;
    const double lx = server->cursor->x, ly = server->cursor->y;

    if (server->tablet.grab_tool == tool) {
        if (server->grab.mode != BiomeCursorMode::Passthrough) {
            cursor_warp(server, lx, ly, time);
            return;
        }
        server->tablet.grab_tool = nullptr; // grab ended elsewhere (e.g. the window closed)
    }
    if (tool->contact == ToolContact::Dropped) {
        return;
    }
    if (tool->contact == ToolContact::Native) {
        wlr_tablet_v2_tablet_tool_notify_motion(tool->v2, lx - tool->origin_x, ly - tool->origin_y);
        return;
    }

    if (tool->contact == ToolContact::None && tool->v2 != nullptr && tool->tablet != nullptr &&
            tool->tablet->v2 != nullptr && !compositor_owns_input(server)) {
        double sx, sy;
        wlr_surface *surface = nullptr;
        desktop_toplevel_at_node(scene_node_at(server, lx, ly, &sx, &sy), &surface);
        if (surface != nullptr && wlr_surface_accepts_tablet_v2(surface, tool->tablet->v2)) {
            if (tool->v2->focused_surface != surface) {
                update_decoration_hover(server, nullptr, biome_decoration::Region::None);
                wlr_seat_pointer_notify_clear_focus(server->seat);
                cursor_set_xcursor(server, "default"); // not every client sets one for tools
                wlr_tablet_v2_tablet_tool_notify_proximity_in(tool->v2, tool->tablet->v2, surface);
            }
            tool->origin_x = lx - sx;
            tool->origin_y = ly - sy;
            wlr_tablet_v2_tablet_tool_notify_motion(tool->v2, sx, sy);
            return;
        }
    }
    if (tool->v2 != nullptr) {
        wlr_tablet_v2_tablet_tool_notify_proximity_out(tool->v2);
    }
    cursor_warp(server, lx, ly, time);
    wlr_seat_pointer_notify_frame(server->seat);
}

// An xdg_popup grab only sees pointer, keyboard and touch, so a pen press on
// another client has to dismiss it here.
static void dismiss_foreign_popup(BiomeServer *server, wlr_surface *surface) {
    wlr_seat *seat = server->seat;
    if (seat->drag != nullptr || !wlr_seat_pointer_has_grab(seat)) {
        return;
    }
    auto *grab = static_cast<wlr_xdg_popup_grab *>(seat->pointer_state.grab->data);
    if (grab->client != wl_resource_get_client(surface->resource)) {
        wlr_seat_pointer_end_grab(seat);
    }
}

static void send_native_press(BiomeTabletTool *tool, uint32_t button, bool pressed) {
    if (button != BTN_TOUCH) {
        wlr_tablet_v2_tablet_tool_notify_button(tool->v2, button,
            pressed ? ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED : ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED);
    } else if (pressed) {
        wlr_tablet_v2_tablet_tool_notify_down(tool->v2);
    } else {
        wlr_tablet_v2_tablet_tool_notify_up(tool->v2);
    }
}

static ToolContact begin_contact(BiomeTabletTool *tool, uint32_t button) {
    BiomeServer *server = tool->server;
    wlr_surface *surface = tool->v2 != nullptr ? tool->v2->focused_surface : nullptr;
    if (surface == nullptr || compositor_owns_input(server)) {
        return ToolContact::Pointer;
    }
    if (cursor_begin_super_drag(server, emulated_button(button))) {
        wlr_tablet_v2_tablet_tool_notify_proximity_out(tool->v2);
        return ToolContact::Pointer;
    }
    interrupt_modifier_tap(server, false);
    dismiss_foreign_popup(server, surface);
    double sx, sy;
    wlr_surface *hit = nullptr;
    BiomeToplevel *toplevel = desktop_toplevel_at(server, server->cursor->x, server->cursor->y, &hit, &sx, &sy);
    focus_for_press(server, hit == surface ? toplevel : nullptr, surface);
    return ToolContact::Native;
}

static void handle_press(BiomeTabletTool *tool, uint32_t time, uint32_t button, bool pressed) {
    BiomeServer *server = tool->server;
    auto it = std::find(tool->held.begin(), tool->held.end(), button);
    if (pressed == (it != tool->held.end())) {
        return;
    }
    if (pressed) {
        bool super_drag = false;
        if (tool->held.empty()) {
            route_motion(tool, time); // the surface may have moved since the last motion
            tool->contact = begin_contact(tool, button);
            super_drag = server->grab.super_button != 0;
        }
        tool->held.push_back(button);
        if (tool->contact == ToolContact::Native) {
            send_native_press(tool, button, true);
        } else if (tool->contact == ToolContact::Pointer && !super_drag) {
            emulate_button(server, time, button, true);
        }
        return;
    }

    tool->held.erase(it);
    if (tool->contact == ToolContact::Native) {
        send_native_press(tool, button, false);
    } else if (tool->contact == ToolContact::Pointer) {
        emulate_button(server, time, button, false);
    }
    if (tool->held.empty()) {
        end_tool_grab(tool);
        tool->contact = ToolContact::None;
        route_motion(tool, time);
    }
}

bool tablet_begin_grab(BiomeServer *server, wlr_surface *root) {
    BiomeTabletTool *tool;
    wl_list_for_each(tool, &server->tablet.tools, link) {
        if (root != nullptr && tool->contact == ToolContact::Native && tool->v2->focused_surface != nullptr &&
                wlr_surface_get_root_surface(tool->v2->focused_surface) == root) {
            server->tablet.grab_tool = tool;
            return true;
        }
    }
    return false;
}

void tablet_clear_focus(BiomeServer *server) {
    BiomeTabletTool *tool;
    wl_list_for_each(tool, &server->tablet.tools, link) {
        end_tool_grab(tool);
        if (tool->contact == ToolContact::Native) {
            for (uint32_t button : tool->held) {
                send_native_press(tool, button, false);
            }
        } else if (tool->contact == ToolContact::Pointer) {
            cancel_emulated(tool);
        }
        if (!tool->held.empty()) {
            tool->contact = ToolContact::Dropped;
        }
        if (tool->v2 != nullptr) {
            wlr_tablet_v2_tablet_tool_notify_proximity_out(tool->v2);
        }
    }
}

// --- wlr_cursor events ---

static void tablet_handle_axis(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeTabletState, axis);
    auto *event = static_cast<wlr_tablet_tool_axis_event *>(data);
    idle_notify_activity(server);
    BiomeTabletTool *tool = tool_for(server, event->tool, event->tablet);

    const bool has_x = event->updated_axes & WLR_TABLET_TOOL_AXIS_X;
    const bool has_y = event->updated_axes & WLR_TABLET_TOOL_AXIS_Y;
    if (has_x || has_y) {
        if (event->tool->type == WLR_TABLET_TOOL_TYPE_MOUSE || event->tool->type == WLR_TABLET_TOOL_TYPE_LENS) {
            wlr_cursor_move(server->cursor, &event->tablet->base, event->dx, event->dy);
        } else {
            wlr_cursor_warp_absolute(server->cursor, &event->tablet->base, has_x ? event->x : NAN,
                has_y ? event->y : NAN);
        }
        route_motion(tool, event->time_msec);
    }

    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_TILT_X) {
        tool->tilt_x = event->tilt_x;
    }
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_TILT_Y) {
        tool->tilt_y = event->tilt_y;
    }
    if (tool->v2 == nullptr) {
        return;
    }
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_PRESSURE) {
        wlr_tablet_v2_tablet_tool_notify_pressure(tool->v2, event->pressure);
    }
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_DISTANCE) {
        wlr_tablet_v2_tablet_tool_notify_distance(tool->v2, event->distance);
    }
    if (event->updated_axes & (WLR_TABLET_TOOL_AXIS_TILT_X | WLR_TABLET_TOOL_AXIS_TILT_Y)) {
        wlr_tablet_v2_tablet_tool_notify_tilt(tool->v2, tool->tilt_x, tool->tilt_y);
    }
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_ROTATION) {
        wlr_tablet_v2_tablet_tool_notify_rotation(tool->v2, event->rotation);
    }
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_SLIDER) {
        wlr_tablet_v2_tablet_tool_notify_slider(tool->v2, event->slider);
    }
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_WHEEL) {
        wlr_tablet_v2_tablet_tool_notify_wheel(tool->v2, event->wheel_delta, 0);
    }
}

static void tablet_handle_proximity(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeTabletState, proximity);
    auto *event = static_cast<wlr_tablet_tool_proximity_event *>(data);
    idle_notify_activity(server);
    BiomeTabletTool *tool = tool_for(server, event->tool, event->tablet);
    if (event->state == WLR_TABLET_TOOL_PROXIMITY_IN) {
        // A tablet mouse picks up from wherever the cursor is.
        if (event->tool->type != WLR_TABLET_TOOL_TYPE_MOUSE && event->tool->type != WLR_TABLET_TOOL_TYPE_LENS) {
            wlr_cursor_warp_absolute(server->cursor, &event->tablet->base, event->x, event->y);
        }
        route_motion(tool, event->time_msec);
        return;
    }
    while (!tool->held.empty()) { // libinput releases these first; don't rely on it
        handle_press(tool, event->time_msec, tool->held.back(), false);
    }
    if (tool->v2 != nullptr) {
        wlr_tablet_v2_tablet_tool_notify_proximity_out(tool->v2);
    }
    cursor_rebase(server); // hand the spot back to the pointer
    wlr_seat_pointer_notify_frame(server->seat);
}

static void tablet_handle_tip(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeTabletState, tip);
    auto *event = static_cast<wlr_tablet_tool_tip_event *>(data);
    idle_notify_activity(server);
    handle_press(tool_for(server, event->tool, event->tablet), event->time_msec, BTN_TOUCH,
        event->state == WLR_TABLET_TOOL_TIP_DOWN);
}

static void tablet_handle_button(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeTabletState, button);
    auto *event = static_cast<wlr_tablet_tool_button_event *>(data);
    idle_notify_activity(server);
    handle_press(tool_for(server, event->tool, event->tablet), event->time_msec, event->button,
        event->state == WLR_BUTTON_PRESSED);
}

void tablet_init(BiomeServer *server) {
    BiomeTabletState &t = server->tablet;
    t.server = server;
    wl_list_init(&t.devices);
    wl_list_init(&t.tools);
    wl_list_init(&t.pads);
    t.manager = wlr_tablet_v2_create(server->display);
    auto &ev = server->cursor->events;
    add_listener(&t.axis, &ev.tablet_tool_axis, tablet_handle_axis);
    add_listener(&t.proximity, &ev.tablet_tool_proximity, tablet_handle_proximity);
    add_listener(&t.tip, &ev.tablet_tool_tip, tablet_handle_tip);
    add_listener(&t.button, &ev.tablet_tool_button, tablet_handle_button);
    add_listener(&t.layout_change, &server->output_layout->events.change, tablet_handle_layout_change);
    add_listener(&t.focus_change, &server->seat->keyboard_state.events.focus_change, tablet_handle_keyboard_focus);
}

void tablet_finish(BiomeServer *server) {
    BiomeTabletState &t = server->tablet;
    wl_list_remove(&t.axis.link);
    wl_list_remove(&t.proximity.link);
    wl_list_remove(&t.tip.link);
    wl_list_remove(&t.button.link);
    wl_list_remove(&t.layout_change.link);
    wl_list_remove(&t.focus_change.link);
}
