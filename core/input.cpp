// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/input.h"

#include "core/cursor.h"
#include "core/keybindings.h"
#include "core/touch.h"
#include "desktop/idle.h"
#include "desktop/switcher.h"
#include "desktop/window_menu.h"
#include "desktop/xdg_activation.h"

#include <xkbcommon/xkbcommon.h>


static void server_new_input(wl_listener *listener, void *data);
static void server_new_virtual_keyboard(wl_listener *listener, void *data);
static void server_new_virtual_pointer(wl_listener *listener, void *data);
static void server_new_shortcuts_inhibitor(wl_listener *listener, void *data);
static void seat_request_cursor(wl_listener *listener, void *data);
static void seat_request_set_selection(wl_listener *listener, void *data);
static void seat_request_set_primary_selection(wl_listener *listener, void *data);
static void seat_request_start_drag(wl_listener *listener, void *data);
static void seat_start_drag(wl_listener *listener, void *data);

void input_init(BiomeServer *server) {
    server->input.server = server;
    wl_list_init(&server->input.keyboards);
    server->input.new_input.notify = server_new_input;
    wl_signal_add(&server->backend->events.new_input, &server->input.new_input);
    server->seat = wlr_seat_create(server->display, "seat0");
    server->input.request_cursor.notify = seat_request_cursor;
    wl_signal_add(&server->seat->events.request_set_cursor, &server->input.request_cursor);
    server->input.request_set_selection.notify = seat_request_set_selection;
    wl_signal_add(&server->seat->events.request_set_selection, &server->input.request_set_selection);
    server->input.request_set_primary_selection.notify = seat_request_set_primary_selection;
    wl_signal_add(&server->seat->events.request_set_primary_selection, &server->input.request_set_primary_selection);
    server->input.request_start_drag.notify = seat_request_start_drag;
    wl_signal_add(&server->seat->events.request_start_drag, &server->input.request_start_drag);
    server->input.start_drag.notify = seat_start_drag;
    wl_signal_add(&server->seat->events.start_drag, &server->input.start_drag);

    server->input.virtual_keyboard_manager = wlr_virtual_keyboard_manager_v1_create(server->display);
    server->input.new_virtual_keyboard.notify = server_new_virtual_keyboard;
    wl_signal_add(&server->input.virtual_keyboard_manager->events.new_virtual_keyboard,
        &server->input.new_virtual_keyboard);

    server->input.virtual_pointer_manager = wlr_virtual_pointer_manager_v1_create(server->display);
    server->input.new_virtual_pointer.notify = server_new_virtual_pointer;
    wl_signal_add(&server->input.virtual_pointer_manager->events.new_virtual_pointer,
        &server->input.new_virtual_pointer);

    server->input.shortcuts_inhibit = wlr_keyboard_shortcuts_inhibit_v1_create(server->display);
    server->input.new_shortcuts_inhibitor.notify = server_new_shortcuts_inhibitor;
    wl_signal_add(&server->input.shortcuts_inhibit->events.new_inhibitor,
        &server->input.new_shortcuts_inhibitor);
}

void input_finish(BiomeServer *server) {
    wl_list_remove(&server->input.new_shortcuts_inhibitor.link);
    wl_list_remove(&server->input.new_virtual_pointer.link);
    wl_list_remove(&server->input.new_virtual_keyboard.link);
    wl_list_remove(&server->input.new_input.link);
    wl_list_remove(&server->input.request_cursor.link);
    wl_list_remove(&server->input.request_set_selection.link);
    wl_list_remove(&server->input.request_set_primary_selection.link);
    wl_list_remove(&server->input.request_start_drag.link);
    wl_list_remove(&server->input.start_drag.link);
}

static void keyboard_handle_modifiers(wl_listener *listener, void *data) {
    (void)data;
    BiomeKeyboard *keyboard = wl_container_of(listener, keyboard, modifiers);
    // A seat can only have one active keyboard - a Wayland protocol
    // limitation, not wlroots - so every connected keyboard is assigned to
    // the same seat, swapping out the underlying wlr_keyboard transparently.
    wlr_seat_set_keyboard(keyboard->server->seat, keyboard->wlr);
    wlr_seat_keyboard_notify_modifiers(keyboard->server->seat,
        &keyboard->wlr->modifiers);

    if (!(wlr_keyboard_get_modifiers(keyboard->wlr) & WLR_MODIFIER_ALT)) {
        switcher_commit(keyboard->server);
    }
}

static void keyboard_handle_key(wl_listener *listener, void *data) {
    BiomeKeyboard *keyboard = wl_container_of(listener, keyboard, key);
    BiomeServer *server = keyboard->server;
    auto *event = static_cast<wlr_keyboard_key_event *>(data);
    wlr_seat *seat = server->seat;

    idle_notify_activity(server);

    uint32_t keycode = event->keycode + 8; // libinput keycode -> xkbcommon
    const xkb_keysym_t *syms = nullptr;
    int nsyms = 0;
    xkb_keysym_t level0 = XKB_KEY_NoSymbol;
    if (keyboard->wlr->xkb_state != nullptr && keyboard->wlr->keymap != nullptr) {
        nsyms = xkb_state_key_get_syms(keyboard->wlr->xkb_state, keycode, &syms);
        const xkb_keysym_t *base;
        const xkb_layout_index_t layout = xkb_state_key_get_layout(keyboard->wlr->xkb_state, keycode);
        if (xkb_keymap_key_get_syms_by_level(keyboard->wlr->keymap, keycode, layout, 0, &base) > 0) {
            level0 = base[0];
        }
    }

    // An open window menu is modal for the keyboard, except Meta/Ctrl/Alt chords:
    // those go to the global bindings first (menu below only gets leftovers).
    uint32_t modifiers = wlr_keyboard_get_modifiers(keyboard->wlr);
    const bool pressed = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;
    const bool chord = pressed && (modifiers & (WLR_MODIFIER_LOGO | WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)) != 0;
    auto menu_key = [&]() {
        bool consumed = false;
        for (int i = 0; i < nsyms; i++) {
            consumed |= window_menu_key(server, keycode, syms[i], pressed);
        }
        if (nsyms == 0) {
            consumed = window_menu_key(server, keycode, XKB_KEY_NoSymbol, pressed);
        }
        return consumed;
    };
    if (!chord && menu_key()) {
        return;
    }
    for (int i = 0; pressed && i < nsyms; i++) {
        if (syms[i] == XKB_KEY_Escape && touch_identify_dismiss(server)) {
            return;
        }
    }

    // handle_key_press() runs on every press regardless of which modifiers
    // are held - portal-registered shortcuts (core/keybindings.h) aren't
    // restricted to Alt-chords the way Biome's own built-in bindings are.
    bool handled = false;
    if (pressed) {
        for (int i = 0; i < nsyms; i++) {
            handled |= handle_key_press(server, keyboard->wlr, event->keycode, syms[i], level0, modifiers);
        }
        if (chord && !handled) {
            handled = menu_key();
        }
    } else if (handle_key_release(server, keyboard->wlr, event->keycode)) {
        handled = true;
    }

    // Runs on both press and release, independent of handle_key_press()
    // above - a bare-modifier trigger fires on release, not press.
    const bool consumed = handled;
    for (int i = 0; i < nsyms; i++) {
        if (handle_modifier_tap(server, syms[i], modifiers, pressed, consumed)) {
            handled = true;
        }
    }

    // Tab/ISO_Left_Tab release while the switcher is up - handle_key_press()
    // above already swallowed its press (handle_switcher_key()), but only
    // runs on presses, so the matching release needs its own swallow here.
    if (!pressed) {
        for (int i = 0; i < nsyms; i++) {
            if (handle_switcher_key_release(server, syms[i])) {
                handled = true;
            }
        }
    }

    if (pressed) {
        wlr_surface *focused = seat->keyboard_state.focused_surface;
        xdg_activation_note_press(server,
            !handled && focused != nullptr ? wl_resource_get_client(focused->resource) : nullptr);
    }

    if (!handled) {
        wlr_seat_set_keyboard(seat, keyboard->wlr);
        wlr_seat_keyboard_notify_key(seat, event->time_msec,
            event->keycode, event->state);
    }
}

void input_update_seat_capabilities(BiomeServer *server) {
    // Biome always has a cursor, even with no pointer devices, so the
    // pointer capability is always advertised.
    uint32_t caps = WL_SEAT_CAPABILITY_POINTER;
    if (!wl_list_empty(&server->input.keyboards)) {
        caps |= WL_SEAT_CAPABILITY_KEYBOARD;
    }
    if (touch_has_devices(server)) {
        caps |= WL_SEAT_CAPABILITY_TOUCH;
    }
    wlr_seat_set_capabilities(server->seat, caps);
}

static void keyboard_handle_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeKeyboard *keyboard = wl_container_of(listener, keyboard, destroy);
    BiomeServer *server = keyboard->server;
    wlr_keyboard *wlr = keyboard->wlr;
    wl_list_remove(&keyboard->modifiers.link);
    wl_list_remove(&keyboard->key.link);
    wl_list_remove(&keyboard->destroy.link);
    wl_list_remove(&keyboard->link);
    release_keyboard_bindings(server, wlr);
    free(keyboard);

    // Restore the seat's active keyboard (preferring a physical one) so a
    // transient virtual keyboard doesn't leave the seat without a keyboard or keymap.
    wlr_keyboard *active = wlr_seat_get_keyboard(server->seat);
    if (active == wlr || active == nullptr) {
        wlr_keyboard *fallback = nullptr;
        BiomeKeyboard *kb;
        wl_list_for_each(kb, &server->input.keyboards, link) {
            if (wlr_input_device_get_virtual_keyboard(&kb->wlr->base) == nullptr) {
                fallback = kb->wlr;
                break;
            }
            if (fallback == nullptr || (fallback->keymap == nullptr && kb->wlr->keymap != nullptr)) {
                fallback = kb->wlr;
            }
        }
        wlr_seat_set_keyboard(server->seat, fallback);
    }
    input_update_seat_capabilities(server);
}

static void attach_keyboard(BiomeServer *server, wlr_keyboard *wlr_keyboard, bool is_virtual) {
    auto *keyboard = static_cast<BiomeKeyboard *>(calloc(1, sizeof(BiomeKeyboard)));
    keyboard->server = server;
    keyboard->wlr = wlr_keyboard;

    if (!is_virtual) {
        // Default XKB keymap (e.g. layout = "us"). Virtual keyboards supply their own.
        xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        xkb_keymap *keymap = xkb_keymap_new_from_names(context, nullptr,
            XKB_KEYMAP_COMPILE_NO_FLAGS);

        wlr_keyboard_set_keymap(wlr_keyboard, keymap);
        xkb_keymap_unref(keymap);
        xkb_context_unref(context);
    }
    wlr_keyboard_set_repeat_info(wlr_keyboard, 25, 600);

    keyboard->modifiers.notify = keyboard_handle_modifiers;
    wl_signal_add(&wlr_keyboard->events.modifiers, &keyboard->modifiers);
    keyboard->key.notify = keyboard_handle_key;
    wl_signal_add(&wlr_keyboard->events.key, &keyboard->key);
    keyboard->destroy.notify = keyboard_handle_destroy;
    wl_signal_add(&wlr_keyboard->base.events.destroy, &keyboard->destroy);

    // Avoid broadcasting NO_KEYMAP from a fresh virtual keyboard while another is active.
    if (!is_virtual || wlr_seat_get_keyboard(server->seat) == nullptr) {
        wlr_seat_set_keyboard(server->seat, keyboard->wlr);
    }
    wl_list_insert(&server->input.keyboards, &keyboard->link);
}

static void server_new_keyboard(BiomeServer *server, wlr_input_device *device) {
    attach_keyboard(server, wlr_keyboard_from_input_device(device), false);
}

static void server_new_pointer(BiomeServer *server, wlr_input_device *device) {
    wlr_cursor_attach_input_device(server->cursor, device);
}

static void server_new_virtual_keyboard(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeInput, new_virtual_keyboard);
    auto *vk = static_cast<wlr_virtual_keyboard_v1 *>(data);
    attach_keyboard(server, &vk->keyboard, true);
    input_update_seat_capabilities(server);
}

// Tracks a virtual pointer's suggested_output mapping; wlr_cursor does not
// clear mapped_output when an output is destroyed.
struct BiomeVirtualPointer {
    BiomeServer *server = nullptr;
    wlr_input_device *device = nullptr;
    wlr_output *output = nullptr;
    wl_listener device_destroy = {};
    wl_listener output_destroy = {};
};

static void virtual_pointer_handle_output_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeVirtualPointer *vp = wl_container_of(listener, vp, output_destroy);
    wlr_cursor_map_input_to_output(vp->server->cursor, vp->device, nullptr);
    wl_list_remove(&vp->output_destroy.link);
    vp->output = nullptr;
}

static void virtual_pointer_handle_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeVirtualPointer *vp = wl_container_of(listener, vp, device_destroy);
    wl_list_remove(&vp->device_destroy.link);
    if (vp->output != nullptr) {
        wl_list_remove(&vp->output_destroy.link);
    }
    free(vp);
}

static void server_new_virtual_pointer(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeInput, new_virtual_pointer);
    auto *event = static_cast<wlr_virtual_pointer_v1_new_pointer_event *>(data);
    wlr_input_device *device = &event->new_pointer->pointer.base;
    wlr_cursor_attach_input_device(server->cursor, device);
    if (event->suggested_output != nullptr) {
        wlr_cursor_map_input_to_output(server->cursor, device, event->suggested_output);
        auto *vp = static_cast<BiomeVirtualPointer *>(calloc(1, sizeof(BiomeVirtualPointer)));
        vp->server = server;
        vp->device = device;
        vp->output = event->suggested_output;
        vp->device_destroy.notify = virtual_pointer_handle_destroy;
        wl_signal_add(&device->events.destroy, &vp->device_destroy);
        vp->output_destroy.notify = virtual_pointer_handle_output_destroy;
        wl_signal_add(&event->suggested_output->events.destroy, &vp->output_destroy);
    }
}

static void server_new_shortcuts_inhibitor(wl_listener *listener, void *data) {
    (void)listener;
    auto *inhibitor = static_cast<wlr_keyboard_shortcuts_inhibitor_v1 *>(data);
    wlr_keyboard_shortcuts_inhibitor_v1_activate(inhibitor);
}

static void server_new_input(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeInput, new_input);
    auto *device = static_cast<wlr_input_device *>(data);
    switch (device->type) {
    case WLR_INPUT_DEVICE_KEYBOARD:
        server_new_keyboard(server, device);
        break;
    case WLR_INPUT_DEVICE_POINTER:
        server_new_pointer(server, device);
        break;
    case WLR_INPUT_DEVICE_TOUCH:
        touch_new_device(server, device);
        break;
    default:
        break;
    }
    input_update_seat_capabilities(server);
}

static void seat_request_cursor(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeInput, request_cursor);
    auto *event = static_cast<wlr_seat_pointer_request_set_cursor_event *>(data);
    wlr_seat_client *focused_client = server->seat->pointer_state.focused_client;
    // Any client can send this, so only honor it from the one that actually
    // has pointer focus.
    if (focused_client == event->seat_client) {
        server->pointer.xcursor_name[0] = '\0';
        wlr_cursor_set_surface(server->cursor, event->surface,
            event->hotspot_x, event->hotspot_y);
    }
}

static void seat_request_set_selection(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeInput, request_set_selection);
    auto *event = static_cast<wlr_seat_request_set_selection_event *>(data);
    wlr_seat_set_selection(server->seat, event->source, event->serial);
}

static void seat_request_set_primary_selection(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeInput, request_set_primary_selection);
    auto *event = static_cast<wlr_seat_request_set_primary_selection_event *>(data);
    wlr_seat_set_primary_selection(server->seat, event->source, event->serial);
}

static void seat_request_start_drag(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeInput, request_start_drag);
    auto *event = static_cast<wlr_seat_request_start_drag_event *>(data);
    if (server->session_locked) {
        wlr_data_source_destroy(event->drag->source);
        return;
    }
    wlr_touch_point *point = nullptr;
    if (wlr_seat_validate_pointer_grab_serial(server->seat, event->origin, event->serial)) {
        wlr_seat_start_pointer_drag(server->seat, event->drag, event->serial);
        return;
    }
    if (wlr_seat_validate_touch_grab_serial(server->seat, event->origin, event->serial, &point)) {
        wlr_seat_start_touch_drag(server->seat, event->drag, event->serial, point);
        return;
    }
    // Cancel any attached source (also destroys the rejected wlr_drag).
    wlr_data_source_destroy(event->drag->source);
}

static void seat_start_drag(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeInput, start_drag);
    auto *drag = static_cast<wlr_drag *>(data);
    if (drag->icon != nullptr) {
        double lx = server->cursor->x, ly = server->cursor->y;
        if (drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_TOUCH) {
            touch_point_position(server, drag->grab_touch_id, &lx, &ly);
        }
        drag_icon_create(server, drag->icon, lx, ly);
    }
}
