// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/text_input.h"

#include "core/input.h"

#include <algorithm>

struct BiomeTextInput {
    wl_list link = {};
    BiomeServer *server = nullptr;
    wlr_text_input_v3 *wlr = nullptr;
    wl_listener enable = {};
    wl_listener commit = {};
    wl_listener disable = {};
    wl_listener destroy = {};
};

struct BiomeInputPopup {
    wl_list link = {};
    BiomeServer *server = nullptr;
    wlr_input_popup_surface_v2 *wlr = nullptr;
    wlr_scene_tree *tree = nullptr;
    wlr_box sent_rectangle = {};
    wl_listener commit = {};
    wl_listener destroy = {};
};

namespace {

void add_listener(wl_listener *listener, wl_signal *signal, wl_notify_func_t notify) {
    listener->notify = notify;
    wl_signal_add(signal, listener);
}

// --- Keyboard grab ---

// The IM only gets keys while a text field is active, and never on the lock
// screen: a broken IM must not be able to keep the password from being typed.
wlr_input_method_keyboard_grab_v2 *active_grab(BiomeServer *server) {
    const BiomeTextInputRelay &relay = server->text_input;
    if (relay.active == nullptr || server->session_locked) {
        return nullptr;
    }
    return relay.input_method->keyboard_grab;
}

bool is_input_method_keyboard(BiomeServer *server, wlr_keyboard *keyboard) {
    wlr_input_method_v2 *im = server->text_input.input_method;
    wlr_virtual_keyboard_v1 *vk = keyboard != nullptr && im != nullptr
        ? wlr_input_device_get_virtual_keyboard(&keyboard->base) : nullptr;
    return vk != nullptr && wl_resource_get_client(vk->resource) == wl_resource_get_client(im->resource);
}

// Hands the client back to the real keyboard, with its current modifiers.
void restore_source_keyboard(BiomeServer *server) {
    wlr_keyboard *source = text_input_source_keyboard(server);
    if (source != nullptr) {
        wlr_seat_set_keyboard(server->seat, source);
        wlr_seat_keyboard_notify_modifiers(server->seat, &source->modifiers);
    }
}

void handle_grab_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeServer *server = biome_server_from(listener, BiomeTextInputRelay, grab_destroy);
    wl_list_remove(&server->text_input.grab_destroy.link);
    server->text_input.grabbed_keys.clear();
    restore_source_keyboard(server);
}

void handle_grab_keyboard(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeTextInputRelay, grab_keyboard);
    auto *grab = static_cast<wlr_input_method_keyboard_grab_v2 *>(data);
    wlr_input_method_keyboard_grab_v2_set_keyboard(grab, text_input_source_keyboard(server));
    add_listener(&server->text_input.grab_destroy, &grab->events.destroy, handle_grab_destroy);
}

// --- Popups ---

// Below the cursor rectangle, or above it if there's more room there.
wlr_box place_popup(const wlr_box &cursor, int width, int height, const wlr_box &output) {
    const int right = output.x + output.width, bottom = output.y + output.height;
    const int room_below = bottom - (cursor.y + cursor.height);
    const int room_above = cursor.y - output.y;
    const bool below = room_below >= height || room_below >= room_above;
    wlr_box box = {cursor.x, below ? cursor.y + cursor.height : cursor.y - height, width, height};
    box.x = std::max(std::min(box.x, right - width), output.x);
    box.y = std::max(std::min(box.y, bottom - height), output.y);
    return box;
}

void popup_update(BiomeInputPopup *popup) {
    BiomeServer *server = popup->server;
    BiomeTextInput *active = server->text_input.active;
    wlr_surface *surface = popup->wlr->surface;
    wlr_surface *focused = active != nullptr ? active->wlr->focused_surface : nullptr;
    double ox, oy;
    const bool visible = focused != nullptr && surface->mapped && !server->session_locked &&
        surface_layout_origin(server, focused, &ox, &oy);
    wlr_scene_node_set_enabled(&popup->tree->node, visible);
    if (!visible) {
        return;
    }

    const wlr_text_input_v3_state &state = active->wlr->current;
    const bool has_cursor = (state.features & WLR_TEXT_INPUT_V3_FEATURE_CURSOR_RECTANGLE) != 0;
    wlr_box cursor = has_cursor ? state.cursor_rectangle
                                : wlr_box{0, 0, focused->current.width, focused->current.height};
    cursor.x += static_cast<int>(ox);
    cursor.y += static_cast<int>(oy);

    double cx, cy;
    wlr_output_layout_closest_point(server->output_layout, nullptr,
        cursor.x + cursor.width / 2.0, cursor.y + cursor.height / 2.0, &cx, &cy);
    wlr_output *output = wlr_output_layout_output_at(server->output_layout, cx, cy);
    if (output == nullptr) {
        return;
    }
    wlr_box output_box;
    wlr_output_layout_get_box(server->output_layout, output, &output_box);
    const wlr_box box = place_popup(cursor, surface->current.width, surface->current.height, output_box);
    wlr_scene_node_set_position(&popup->tree->node, box.x, box.y);

    wlr_box relative = {cursor.x - box.x, cursor.y - box.y, cursor.width, cursor.height};
    if (has_cursor && !wlr_box_equal(&relative, &popup->sent_rectangle)) {
        popup->sent_rectangle = relative;
        wlr_input_popup_surface_v2_send_text_input_rectangle(popup->wlr, &relative);
    }
}

void handle_popup_commit(wl_listener *listener, void *data) {
    (void)data;
    BiomeInputPopup *popup = wl_container_of(listener, popup, commit);
    popup_update(popup);
}

void handle_popup_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeInputPopup *popup = wl_container_of(listener, popup, destroy);
    wl_list_remove(&popup->commit.link);
    wl_list_remove(&popup->destroy.link);
    wl_list_remove(&popup->link);
    wlr_scene_node_destroy(&popup->tree->node);
    delete popup;
}

void handle_new_popup(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeTextInputRelay, new_popup);
    auto *popup = new BiomeInputPopup;
    popup->server = server;
    popup->wlr = static_cast<wlr_input_popup_surface_v2 *>(data);
    popup->tree = wlr_scene_tree_create(server->layers.osd);
    wlr_scene_node_lower_to_bottom(&popup->tree->node); // under the switcher and menus
    wlr_scene_subsurface_tree_create(popup->tree, popup->wlr->surface);
    add_listener(&popup->commit, &popup->wlr->surface->events.commit, handle_popup_commit);
    add_listener(&popup->destroy, &popup->wlr->events.destroy, handle_popup_destroy);
    wl_list_insert(&server->text_input.popups, &popup->link);
    popup_update(popup);
}

// --- Relay ---

void send_state(BiomeTextInput *input) {
    wlr_input_method_v2 *im = input->server->text_input.input_method;
    const wlr_text_input_v3_state &state = input->wlr->current;
    if ((state.features & WLR_TEXT_INPUT_V3_FEATURE_SURROUNDING_TEXT) != 0) {
        wlr_input_method_v2_send_surrounding_text(im, state.surrounding.text,
            state.surrounding.cursor, state.surrounding.anchor);
    }
    wlr_input_method_v2_send_text_change_cause(im, state.text_change_cause);
    if ((state.features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE) != 0) {
        wlr_input_method_v2_send_content_type(im, state.content_type.hint, state.content_type.purpose);
    }
    wlr_input_method_v2_send_done(im);
    text_input_update_popups(input->server);
}

void deactivate(BiomeServer *server) {
    BiomeTextInputRelay &relay = server->text_input;
    if (relay.active == nullptr) {
        return;
    }
    relay.active = nullptr;
    // Keys still down now belong to the client, which saw them in its enter.
    relay.grabbed_keys.clear();
    wlr_input_method_v2_send_deactivate(relay.input_method);
    wlr_input_method_v2_send_done(relay.input_method);
    restore_source_keyboard(server);
    text_input_update_popups(server);
}

// Not just on `enable`: a client that skips `disable` on leave stays enabled in
// wlroots, so its next enable arrives as a plain commit.
void sync_text_input(BiomeTextInput *input) {
    BiomeTextInputRelay &relay = input->server->text_input;
    if (input->wlr->focused_surface == nullptr || relay.input_method == nullptr) {
        return;
    }
    if (!input->wlr->current_enabled) {
        if (relay.active == input) {
            deactivate(input->server);
        }
        return;
    }
    if (relay.active != input) {
        relay.active = input;
        wlr_input_method_v2_send_activate(relay.input_method);
    }
    send_state(input);
}

// Text inputs get no `enter` without an IM, so apps keep their own key handling.
void focus_text_input(BiomeTextInput *input) {
    BiomeServer *server = input->server;
    wlr_surface *surface = server->seat->keyboard_state.focused_surface;
    if (server->text_input.input_method == nullptr || server->session_locked) {
        surface = nullptr;
    }
    if (input->wlr->focused_surface == surface) {
        return;
    }
    if (input->wlr->focused_surface != nullptr) {
        wlr_text_input_v3_send_leave(input->wlr);
    }
    if (surface != nullptr &&
            wl_resource_get_client(input->wlr->resource) == wl_resource_get_client(surface->resource)) {
        wlr_text_input_v3_send_enter(input->wlr, surface);
    }
}

void focus_all(BiomeServer *server) {
    BiomeTextInput *input;
    wl_list_for_each(input, &server->text_input.text_inputs, link) {
        focus_text_input(input);
    }
}

void handle_focus_change(wl_listener *listener, void *data) {
    (void)data;
    BiomeServer *server = biome_server_from(listener, BiomeTextInputRelay, focus_change);
    deactivate(server);
    focus_all(server);
}

void handle_text_input_enable(wl_listener *listener, void *data) {
    (void)data;
    BiomeTextInput *input = wl_container_of(listener, input, enable);
    sync_text_input(input);
}

void handle_text_input_commit(wl_listener *listener, void *data) {
    (void)data;
    BiomeTextInput *input = wl_container_of(listener, input, commit);
    sync_text_input(input);
}

void handle_text_input_disable(wl_listener *listener, void *data) {
    (void)data;
    BiomeTextInput *input = wl_container_of(listener, input, disable);
    sync_text_input(input);
}

void handle_text_input_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeTextInput *input = wl_container_of(listener, input, destroy);
    if (input->server->text_input.active == input) {
        deactivate(input->server);
    }
    wl_list_remove(&input->enable.link);
    wl_list_remove(&input->commit.link);
    wl_list_remove(&input->disable.link);
    wl_list_remove(&input->destroy.link);
    wl_list_remove(&input->link);
    delete input;
}

void handle_new_text_input(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeTextInputRelay, new_text_input);
    auto *input = new BiomeTextInput;
    input->server = server;
    input->wlr = static_cast<wlr_text_input_v3 *>(data);
    add_listener(&input->enable, &input->wlr->events.enable, handle_text_input_enable);
    add_listener(&input->commit, &input->wlr->events.commit, handle_text_input_commit);
    add_listener(&input->disable, &input->wlr->events.disable, handle_text_input_disable);
    add_listener(&input->destroy, &input->wlr->events.destroy, handle_text_input_destroy);
    wl_list_insert(&server->text_input.text_inputs, &input->link);
    focus_text_input(input); // its client may already have keyboard focus
}

void handle_input_method_commit(wl_listener *listener, void *data) {
    (void)data;
    BiomeServer *server = biome_server_from(listener, BiomeTextInputRelay, input_method_commit);
    BiomeTextInput *active = server->text_input.active;
    if (active == nullptr) {
        return;
    }
    const wlr_input_method_v2_state &state = server->text_input.input_method->current;
    if (state.preedit.text != nullptr) {
        wlr_text_input_v3_send_preedit_string(active->wlr, state.preedit.text,
            state.preedit.cursor_begin, state.preedit.cursor_end);
    }
    if (state.commit_text != nullptr) {
        wlr_text_input_v3_send_commit_string(active->wlr, state.commit_text);
    }
    if (state.delete_.before_length != 0 || state.delete_.after_length != 0) {
        wlr_text_input_v3_send_delete_surrounding_text(active->wlr,
            state.delete_.before_length, state.delete_.after_length);
    }
    wlr_text_input_v3_send_done(active->wlr);
}

void handle_input_method_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeServer *server = biome_server_from(listener, BiomeTextInputRelay, input_method_destroy);
    BiomeTextInputRelay &relay = server->text_input;
    wl_list_remove(&relay.input_method_commit.link);
    wl_list_remove(&relay.input_method_destroy.link);
    wl_list_remove(&relay.grab_keyboard.link);
    wl_list_remove(&relay.new_popup.link);
    restore_source_keyboard(server);
    relay.active = nullptr;
    relay.input_method = nullptr;
    focus_all(server);
}

void handle_new_input_method(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeTextInputRelay, new_input_method);
    BiomeTextInputRelay &relay = server->text_input;
    auto *im = static_cast<wlr_input_method_v2 *>(data);
    if (relay.input_method != nullptr) {
        wlr_log(WLR_INFO, "Refusing a second input method");
        wlr_input_method_v2_send_unavailable(im);
        return;
    }
    relay.input_method = im;
    add_listener(&relay.input_method_commit, &im->events.commit, handle_input_method_commit);
    add_listener(&relay.input_method_destroy, &im->events.destroy, handle_input_method_destroy);
    add_listener(&relay.grab_keyboard, &im->events.grab_keyboard, handle_grab_keyboard);
    add_listener(&relay.new_popup, &im->events.new_popup_surface, handle_new_popup);
    focus_all(server);
}

} // namespace

bool text_input_forward_key(BiomeServer *server, wlr_keyboard *keyboard, const wlr_keyboard_key_event *event) {
    std::vector<BiomeGrabbedKey> &keys = server->text_input.grabbed_keys;
    wlr_input_method_keyboard_grab_v2 *grab = active_grab(server);
    const auto held = std::find_if(keys.begin(), keys.end(), [&](const BiomeGrabbedKey &key) {
        return key.keyboard == keyboard && key.keycode == event->keycode;
    });
    if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED) {
        if (held == keys.end()) {
            return false;
        }
        keys.erase(held);
    } else if (grab != nullptr && held == keys.end()) {
        keys.push_back({keyboard, event->keycode});
    }
    if (grab == nullptr) {
        return false;
    }
    wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard);
    wlr_input_method_keyboard_grab_v2_send_key(grab, event->time_msec, event->keycode, event->state);
    return true;
}

bool text_input_forward_modifiers(BiomeServer *server, wlr_keyboard *keyboard) {
    wlr_input_method_keyboard_grab_v2 *grab = active_grab(server);
    if (grab == nullptr) {
        return false;
    }
    wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard);
    wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &keyboard->modifiers);
    return true;
}

void text_input_forget_keyboard(BiomeServer *server, wlr_keyboard *keyboard) {
    std::vector<BiomeGrabbedKey> &keys = server->text_input.grabbed_keys;
    keys.erase(std::remove_if(keys.begin(), keys.end(),
        [&](const BiomeGrabbedKey &key) { return key.keyboard == keyboard; }), keys.end());
}

bool text_input_is_passthrough_keyboard(BiomeServer *server, wlr_keyboard *keyboard) {
    wlr_input_method_v2 *im = server->text_input.input_method;
    return im != nullptr && im->keyboard_grab != nullptr && is_input_method_keyboard(server, keyboard);
}

wlr_keyboard *text_input_source_keyboard(BiomeServer *server) {
    wlr_keyboard *current = wlr_seat_get_keyboard(server->seat);
    if (!is_input_method_keyboard(server, current)) {
        return current;
    }
    wlr_input_method_keyboard_grab_v2 *grab = server->text_input.input_method->keyboard_grab;
    if (grab != nullptr && grab->keyboard != nullptr) {
        return grab->keyboard;
    }
    BiomeKeyboard *keyboard;
    wl_list_for_each(keyboard, &server->input.keyboards, link) {
        if (!keyboard->is_virtual) {
            return keyboard->wlr;
        }
    }
    return current;
}

void text_input_update_popups(BiomeServer *server) {
    BiomeInputPopup *popup;
    wl_list_for_each(popup, &server->text_input.popups, link) {
        popup_update(popup);
    }
}

void text_input_init(BiomeServer *server) {
    BiomeTextInputRelay &relay = server->text_input;
    relay.server = server;
    wl_list_init(&relay.text_inputs);
    wl_list_init(&relay.popups);
    relay.text_input_manager = wlr_text_input_manager_v3_create(server->display);
    relay.input_method_manager = wlr_input_method_manager_v2_create(server->display);
    add_listener(&relay.new_text_input, &relay.text_input_manager->events.new_text_input, handle_new_text_input);
    add_listener(&relay.new_input_method, &relay.input_method_manager->events.new_input_method,
        handle_new_input_method);
    add_listener(&relay.focus_change, &server->seat->keyboard_state.events.focus_change, handle_focus_change);
}

void text_input_finish(BiomeServer *server) {
    wl_list_remove(&server->text_input.new_text_input.link);
    wl_list_remove(&server->text_input.new_input_method.link);
    wl_list_remove(&server->text_input.focus_change.link);
}
