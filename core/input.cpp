// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/input.h"

#include "core/cursor.h"
#include "core/keybindings.h"
#include "core/tablet.h"
#include "core/text_input.h"
#include "core/touch.h"
#include "core/touchpad_config.h"
#include "desktop/idle.h"
#include "desktop/switcher.h"
#include "desktop/window_menu.h"
#include "desktop/xdg_activation.h"

extern "C" {
#include <wlr/backend/libinput.h> // no C++ linkage guards of its own
}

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

namespace {

struct SurfaceSearch {
    wlr_surface *surface = nullptr;
    bool found = false;
    int x = 0, y = 0;
};

void find_surface_buffer(wlr_scene_buffer *buffer, int sx, int sy, void *data) {
    auto *search = static_cast<SurfaceSearch *>(data);
    if (search->found) {
        return;
    }
    wlr_scene_surface *scene_surface = wlr_scene_surface_try_from_buffer(buffer);
    if (scene_surface != nullptr && scene_surface->surface == search->surface) {
        search->found = true;
        search->x = sx;
        search->y = sy;
    }
}

} // namespace

bool surface_layout_origin(BiomeServer *server, wlr_surface *surface, double *x, double *y) {
    SurfaceSearch search;
    search.surface = surface;
    wlr_scene_node_for_each_buffer(&server->scene->tree.node, find_surface_buffer, &search);
    *x = search.x;
    *y = search.y;
    return search.found;
}

void input_init(BiomeServer *server) {
    server->input.server = server;
    wl_list_init(&server->input.keyboards);
    wl_list_init(&server->input.pointers);
    server->input.touchpad_config = load_touchpad_config();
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

constexpr uint32_t kSharedLockMask = WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2;

static uint32_t keyboard_locked_bits(const wlr_keyboard *kb) {
    uint32_t bits = 0;
    for (size_t i = 0; i < WLR_MODIFIER_COUNT; ++i) {
        const uint32_t bit = 1u << i;
        if ((bit & kSharedLockMask) != 0 && kb->mod_indexes[i] != XKB_MOD_INVALID &&
                (kb->modifiers.locked & (1u << kb->mod_indexes[i])) != 0) {
            bits |= bit;
        }
    }
    return bits;
}

static xkb_mod_mask_t xkb_locked_with_shared(const wlr_keyboard *kb, uint32_t shared_locks) {
    xkb_mod_mask_t locked = kb->modifiers.locked;
    for (size_t i = 0; i < WLR_MODIFIER_COUNT; ++i) {
        const uint32_t bit = 1u << i;
        if ((bit & kSharedLockMask) == 0 || kb->mod_indexes[i] == XKB_MOD_INVALID) {
            continue;
        }
        const xkb_mod_mask_t xkb_bit = 1u << kb->mod_indexes[i];
        if ((shared_locks & bit) != 0) {
            locked |= xkb_bit;
        } else {
            locked &= ~xkb_bit;
        }
    }
    return locked;
}

static void sync_physical_keyboard_locks(BiomeServer *server, BiomeKeyboard *source) {
    const uint32_t locks = keyboard_locked_bits(source->wlr);
    if (locks == server->input.shared_locks) {
        return;
    }
    server->input.shared_locks = locks;
    server->input.syncing_locks = true;
    BiomeKeyboard *other;
    wl_list_for_each(other, &server->input.keyboards, link) {
        if (other == source || other->is_virtual || other->wlr->xkb_state == nullptr) {
            continue;
        }
        const xkb_mod_mask_t target = xkb_locked_with_shared(other->wlr, locks);
        if (target != other->wlr->modifiers.locked) {
            wlr_keyboard_notify_modifiers(other->wlr,
                other->wlr->modifiers.depressed, other->wlr->modifiers.latched,
                target, other->wlr->modifiers.group);
        }
    }
    server->input.syncing_locks = false;
}

static void keyboard_handle_modifiers(wl_listener *listener, void *data) {
    (void)data;
    BiomeKeyboard *keyboard = wl_container_of(listener, keyboard, modifiers);
    BiomeServer *server = keyboard->server;
    if (server->input.syncing_locks) {
        return;
    }
    if (text_input_is_passthrough_keyboard(server, keyboard->wlr)) {
        wlr_seat_set_keyboard(server->seat, keyboard->wlr);
        wlr_seat_keyboard_notify_modifiers(server->seat, &keyboard->wlr->modifiers);
        return;
    }
    if (!keyboard->is_virtual) {
        sync_physical_keyboard_locks(server, keyboard);
    }
    // A seat can only have one active keyboard - a Wayland protocol
    // limitation, not wlroots - so every connected keyboard is assigned to
    // the same seat, swapping out the underlying wlr_keyboard transparently.
    if (!text_input_forward_modifiers(server, keyboard->wlr)) {
        wlr_seat_set_keyboard(server->seat, keyboard->wlr);
        wlr_seat_keyboard_notify_modifiers(server->seat,
            &keyboard->wlr->modifiers);
    }

    if (!(wlr_keyboard_get_modifiers(keyboard->wlr) & WLR_MODIFIER_ALT)) {
        switcher_commit(server);
    }
}

static void keyboard_handle_key(wl_listener *listener, void *data) {
    BiomeKeyboard *keyboard = wl_container_of(listener, keyboard, key);
    BiomeServer *server = keyboard->server;
    auto *event = static_cast<wlr_keyboard_key_event *>(data);
    wlr_seat *seat = server->seat;

    if (text_input_is_passthrough_keyboard(server, keyboard->wlr)) {
        wlr_seat_set_keyboard(seat, keyboard->wlr);
        wlr_seat_keyboard_notify_key(seat, event->time_msec, event->keycode, event->state);
        return;
    }

    idle_notify_activity(server);

    uint32_t keycode = event->keycode + 8; // libinput keycode -> xkbcommon
    const xkb_keysym_t *syms = nullptr;
    int nsyms = 0;
    xkb_keysym_t level0 = XKB_KEY_NoSymbol;
    xkb_layout_index_t active_layout = 0;
    if (keyboard->wlr->xkb_state != nullptr && keyboard->wlr->keymap != nullptr) {
        nsyms = xkb_state_key_get_syms(keyboard->wlr->xkb_state, keycode, &syms);
        const xkb_keysym_t *base;
        active_layout = xkb_state_key_get_layout(keyboard->wlr->xkb_state, keycode);
        if (xkb_keymap_key_get_syms_by_level(keyboard->wlr->keymap, keycode, active_layout, 0, &base) > 0) {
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
            consumed |= window_menu_key(server, keyboard->wlr, event->keycode, syms[i]);
        }
        if (nsyms == 0) {
            consumed = window_menu_key(server, keyboard->wlr, event->keycode, XKB_KEY_NoSymbol);
        }
        return consumed;
    };
    if (pressed && !chord && menu_key()) {
        return;
    }
    for (int i = 0; pressed && i < nsyms; i++) {
        if (syms[i] == XKB_KEY_Escape && touch_identify_dismiss(server)) {
            record_swallowed_key(server, keyboard->wlr, event->keycode);
            return;
        }
    }

    // handle_key_press() runs on every press regardless of which modifiers
    // are held - portal-registered shortcuts (core/keybindings.h) aren't
    // restricted to Alt-chords the way Biome's own built-in bindings are.
    bool handled = false;
    if (pressed) {
        for (int i = 0; i < nsyms; i++) {
            const xkb_keysym_t fallback = latin_fallback_keysym(
                keyboard->wlr->keymap, active_layout, event->keycode, syms[i], level0);
            handled |= handle_key_press(server, keyboard->wlr, event->keycode, syms[i], level0, fallback, modifiers);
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

    if (pressed) {
        wlr_surface *focused = seat->keyboard_state.focused_surface;
        xdg_activation_note_press(server,
            !handled && focused != nullptr ? wl_resource_get_client(focused->resource) : nullptr);
    }

    // An IM that got the press needs the release, even one that fired a modifier tap.
    if ((!handled || !pressed) && text_input_forward_key(server, keyboard->wlr, event)) {
        return;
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
    text_input_forget_keyboard(server, wlr);
    free(keyboard);

    // Restore the seat's active keyboard (preferring a physical one) so a
    // transient virtual keyboard doesn't leave the seat without a keyboard or keymap.
    wlr_keyboard *active = wlr_seat_get_keyboard(server->seat);
    if (active == wlr || active == nullptr) {
        wlr_keyboard *fallback = nullptr;
        BiomeKeyboard *kb;
        wl_list_for_each(kb, &server->input.keyboards, link) {
            if (!kb->is_virtual) {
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
    keyboard->is_virtual = is_virtual;

    if (!is_virtual) {
        // Default XKB keymap (e.g. layout = "us"). Virtual keyboards supply their own.
        xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        xkb_keymap *keymap = xkb_keymap_new_from_names(context, nullptr,
            XKB_KEYMAP_COMPILE_NO_FLAGS);

        wlr_keyboard_set_keymap(wlr_keyboard, keymap);
        xkb_keymap_unref(keymap);
        xkb_context_unref(context);

        if (server->input.shared_locks != 0) {
            const xkb_mod_mask_t target = xkb_locked_with_shared(wlr_keyboard, server->input.shared_locks);
            wlr_keyboard_notify_modifiers(wlr_keyboard,
                wlr_keyboard->modifiers.depressed, wlr_keyboard->modifiers.latched,
                target, wlr_keyboard->modifiers.group);
        }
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

struct BiomePointerDevice {
    wl_list link = {};
    wlr_input_device *device = nullptr;
    wl_listener destroy = {};
};

static void log_libinput_status(const char *dev_name, const char *setting, libinput_config_status status) {
    if (status != LIBINPUT_CONFIG_STATUS_SUCCESS) {
        wlr_log(WLR_ERROR, "Touchpad '%s': %s failed (%s)",
            dev_name ? dev_name : "unknown", setting, libinput_config_status_to_str(status));
    }
}

static void apply_touchpad_config(wlr_input_device *device, const TouchpadConfig &cfg) {
    if (!wlr_input_device_is_libinput(device)) {
        return;
    }
    libinput_device *dev = wlr_libinput_get_device_handle(device);
    if (dev == nullptr || libinput_device_config_tap_get_finger_count(dev) <= 0) {
        return;
    }

    const char *name = device->name;

    const libinput_config_tap_state tap =
        cfg.tap ? LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED;
    if (libinput_device_config_tap_get_enabled(dev) != tap) {
        log_libinput_status(name, "tap", libinput_device_config_tap_set_enabled(dev, tap));
    }

    const libinput_config_tap_button_map tap_map =
        cfg.tap_button_map == TouchpadConfig::TapButtonMap::Lmr
            ? LIBINPUT_CONFIG_TAP_MAP_LMR
            : LIBINPUT_CONFIG_TAP_MAP_LRM;
    if (libinput_device_config_tap_get_button_map(dev) != tap_map) {
        log_libinput_status(name, "tap_button_map", libinput_device_config_tap_set_button_map(dev, tap_map));
    }

    const libinput_config_drag_state drag =
        cfg.tap_and_drag ? LIBINPUT_CONFIG_DRAG_ENABLED : LIBINPUT_CONFIG_DRAG_DISABLED;
    if (libinput_device_config_tap_get_drag_enabled(dev) != drag) {
        log_libinput_status(name, "tap_and_drag", libinput_device_config_tap_set_drag_enabled(dev, drag));
    }

    libinput_config_drag_lock_state drag_lock = LIBINPUT_CONFIG_DRAG_LOCK_DISABLED;
    if (cfg.tap_drag_lock == TouchpadConfig::DragLock::Timeout) {
        drag_lock = LIBINPUT_CONFIG_DRAG_LOCK_ENABLED_TIMEOUT;
    } else if (cfg.tap_drag_lock == TouchpadConfig::DragLock::Sticky) {
        drag_lock = LIBINPUT_CONFIG_DRAG_LOCK_ENABLED_STICKY;
    }
    if (libinput_device_config_tap_get_drag_lock_enabled(dev) != drag_lock) {
        log_libinput_status(name, "tap_drag_lock", libinput_device_config_tap_set_drag_lock_enabled(dev, drag_lock));
    }

    const uint32_t click_methods = libinput_device_config_click_get_methods(dev);
    if (click_methods != 0) {
        libinput_config_click_method method = LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER;
        if (cfg.click_method == TouchpadConfig::ClickMethod::ButtonAreas) {
            method = LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS;
        } else if (cfg.click_method == TouchpadConfig::ClickMethod::None) {
            method = LIBINPUT_CONFIG_CLICK_METHOD_NONE;
        }
        if ((method == LIBINPUT_CONFIG_CLICK_METHOD_NONE || (click_methods & method) != 0) &&
                libinput_device_config_click_get_method(dev) != method) {
            log_libinput_status(name, "click_method", libinput_device_config_click_set_method(dev, method));
        }
        if ((click_methods & LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER) != 0) {
            const libinput_config_clickfinger_button_map cf_map =
                cfg.tap_button_map == TouchpadConfig::TapButtonMap::Lmr
                    ? LIBINPUT_CONFIG_CLICKFINGER_MAP_LMR
                    : LIBINPUT_CONFIG_CLICKFINGER_MAP_LRM;
            if (libinput_device_config_click_get_clickfinger_button_map(dev) != cf_map) {
                log_libinput_status(name, "clickfinger_button_map",
                    libinput_device_config_click_set_clickfinger_button_map(dev, cf_map));
            }
        }
    }

    const uint32_t scroll_methods = libinput_device_config_scroll_get_methods(dev);
    if (scroll_methods != 0) {
        libinput_config_scroll_method method = LIBINPUT_CONFIG_SCROLL_2FG;
        if (cfg.scroll_method == TouchpadConfig::ScrollMethod::Edge) {
            method = LIBINPUT_CONFIG_SCROLL_EDGE;
        } else if (cfg.scroll_method == TouchpadConfig::ScrollMethod::None) {
            method = LIBINPUT_CONFIG_SCROLL_NO_SCROLL;
        }
        if ((method == LIBINPUT_CONFIG_SCROLL_NO_SCROLL || (scroll_methods & method) != 0) &&
                libinput_device_config_scroll_get_method(dev) != method) {
            log_libinput_status(name, "scroll_method", libinput_device_config_scroll_set_method(dev, method));
        }
    }
    if (libinput_device_config_scroll_has_natural_scroll(dev)) {
        const int natural = cfg.natural_scroll ? 1 : 0;
        if (libinput_device_config_scroll_get_natural_scroll_enabled(dev) != natural) {
            log_libinput_status(name, "natural_scroll",
                libinput_device_config_scroll_set_natural_scroll_enabled(dev, natural));
        }
    }

    if (libinput_device_config_dwt_is_available(dev)) {
        const libinput_config_dwt_state dwt =
            cfg.disable_while_typing ? LIBINPUT_CONFIG_DWT_ENABLED : LIBINPUT_CONFIG_DWT_DISABLED;
        if (libinput_device_config_dwt_get_enabled(dev) != dwt) {
            log_libinput_status(name, "disable_while_typing", libinput_device_config_dwt_set_enabled(dev, dwt));
        }
    }
    if (libinput_device_config_middle_emulation_is_available(dev)) {
        const libinput_config_middle_emulation_state mid = cfg.middle_emulation
            ? LIBINPUT_CONFIG_MIDDLE_EMULATION_ENABLED
            : LIBINPUT_CONFIG_MIDDLE_EMULATION_DISABLED;
        if (libinput_device_config_middle_emulation_get_enabled(dev) != mid) {
            log_libinput_status(name, "middle_emulation",
                libinput_device_config_middle_emulation_set_enabled(dev, mid));
        }
    }
    if (libinput_device_config_left_handed_is_available(dev)) {
        const int left = cfg.left_handed ? 1 : 0;
        if (libinput_device_config_left_handed_get(dev) != left) {
            log_libinput_status(name, "left_handed", libinput_device_config_left_handed_set(dev, left));
        }
    }

    if (libinput_device_config_accel_is_available(dev)) {
        if (libinput_device_config_accel_get_speed(dev) != cfg.accel_speed) {
            log_libinput_status(name, "accel_speed",
                libinput_device_config_accel_set_speed(dev, cfg.accel_speed));
        }
        const uint32_t profiles = libinput_device_config_accel_get_profiles(dev);
        const libinput_config_accel_profile profile =
            cfg.accel_profile == TouchpadConfig::AccelProfile::Flat
                ? LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT
                : LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;
        if ((profiles & profile) != 0 && libinput_device_config_accel_get_profile(dev) != profile) {
            log_libinput_status(name, "accel_profile",
                libinput_device_config_accel_set_profile(dev, profile));
        }
    }

    const uint32_t send_modes = libinput_device_config_send_events_get_modes(dev);
    if (send_modes != 0) {
        uint32_t mode = LIBINPUT_CONFIG_SEND_EVENTS_ENABLED;
        if (cfg.send_events == TouchpadConfig::SendEvents::Disabled) {
            mode = LIBINPUT_CONFIG_SEND_EVENTS_DISABLED;
        } else if (cfg.send_events == TouchpadConfig::SendEvents::DisabledOnExternalMouse) {
            mode = LIBINPUT_CONFIG_SEND_EVENTS_DISABLED_ON_EXTERNAL_MOUSE;
        }
        if ((mode == LIBINPUT_CONFIG_SEND_EVENTS_ENABLED || (send_modes & mode) != 0) &&
                libinput_device_config_send_events_get_mode(dev) != mode) {
            log_libinput_status(name, "send_events",
                libinput_device_config_send_events_set_mode(dev, mode));
        }
    }

    wlr_log(WLR_DEBUG, "Applied touchpad config to '%s'", name ? name : "unknown");
}

static void pointer_handle_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomePointerDevice *ptr = wl_container_of(listener, ptr, destroy);
    wl_list_remove(&ptr->destroy.link);
    wl_list_remove(&ptr->link);
    free(ptr);
}

static void server_new_pointer(BiomeServer *server, wlr_input_device *device) {
    wlr_cursor_attach_input_device(server->cursor, device);
    auto *ptr = static_cast<BiomePointerDevice *>(calloc(1, sizeof(BiomePointerDevice)));
    ptr->device = device;
    ptr->destroy.notify = pointer_handle_destroy;
    wl_signal_add(&device->events.destroy, &ptr->destroy);
    wl_list_insert(&server->input.pointers, &ptr->link);
    apply_touchpad_config(device, server->input.touchpad_config);
}

void input_reload_touchpad_config(BiomeServer *server, const BiomeConfig &config) {
    const TouchpadConfig fresh = parse_touchpad_config(config);
    if (fresh == server->input.touchpad_config) {
        return;
    }
    server->input.touchpad_config = fresh;
    BiomePointerDevice *ptr;
    wl_list_for_each(ptr, &server->input.pointers, link) {
        apply_touchpad_config(ptr->device, fresh);
    }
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
    case WLR_INPUT_DEVICE_TABLET:
        tablet_new_device(server, device);
        break;
    case WLR_INPUT_DEVICE_TABLET_PAD:
        tablet_new_pad(server, device);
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
