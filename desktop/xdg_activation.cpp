// SPDX-License-Identifier: LGPL-3.0-or-later

#include "desktop/xdg_activation.h"

#include "desktop/toplevel.h"

#include <cstring>

namespace {

constexpr int kXdgActivationActivateOpcode = 2;

struct BiomeActivationToken {
    // The token's seat serial belongs to the client that got the last press.
    bool fresh_at_issue = false;
    uint64_t press_recipient_changes = 0;
    wl_listener destroy = {};
};

void handle_token_destroy(wl_listener *listener, void *data) {
    (void)data;
    BiomeActivationToken *state = wl_container_of(listener, state, destroy);
    wl_list_remove(&state->destroy.link);
    delete state;
}

void attach_state(BiomeServer *server, wlr_xdg_activation_token_v1 *token, bool fresh_at_issue) {
    auto *state = new BiomeActivationToken();
    state->fresh_at_issue = fresh_at_issue;
    state->press_recipient_changes = server->activation.press_recipient_changes;
    state->destroy.notify = handle_token_destroy;
    wl_signal_add(&token->events.destroy, &state->destroy);
    token->data = state;
}

void handle_new_token(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeActivation, new_token);
    auto *token = static_cast<wlr_xdg_activation_token_v1 *>(data);

    // wlroots already checked the serial was sent to the requester; serials
    // are per-client, so this asks "is the requester the last press's recipient".
    bool fresh = false;
    if (token->seat != nullptr && server->activation.last_press_recipient != nullptr) {
        wlr_seat_client *seat_client = wlr_seat_client_for_wl_client(token->seat, server->activation.last_press_recipient);
        fresh = seat_client != nullptr && wlr_seat_client_validate_event_serial(seat_client, token->serial);
    }
    attach_state(server, token, fresh);
}

void handle_request_activate(wl_listener *listener, void *data) {
    BiomeServer *server = biome_server_from(listener, BiomeActivation, request_activate);
    auto *event = static_cast<wlr_xdg_activation_v1_request_activate_event *>(data);

    auto *state = static_cast<BiomeActivationToken *>(event->token->data);
    bool honored = state != nullptr && state->fresh_at_issue &&
        state->press_recipient_changes == server->activation.press_recipient_changes && !server->session_locked;

    // A popup can't be raised or marked urgent; an honored one just gets focus,
    // deferred to map if needed (xdg_popup_map).
    if (wlr_xdg_popup_try_from_wlr_surface(event->surface) != nullptr) {
        if (!honored) {
            return;
        }
        if (event->surface->mapped) {
            grant_keyboard_focus_to_non_toplevel(server, event->surface);
        } else {
            server->activation.unmapped_popup = event->surface;
        }
        return;
    }

    // Unmapped: map-time focus already covers new windows.
    BiomeToplevel *toplevel = toplevel_from_xdg(wlr_xdg_toplevel_try_from_wlr_surface(event->surface));
    if (toplevel == nullptr || !event->surface->mapped) {
        return;
    }

    if (honored) {
        activate_toplevel(toplevel);
    } else {
        set_toplevel_urgent(toplevel, true);
    }
}

// wlroots drops unknown/expired activation tokens without emitting
// request_activate; intercept them before dispatch to mark the target urgent.
void handle_protocol_message(void *user_data, wl_protocol_logger_type direction,
                             const wl_protocol_logger_message *message) {
    if (direction != WL_PROTOCOL_LOGGER_REQUEST || message->message_opcode != kXdgActivationActivateOpcode ||
        message->arguments_count != 2 || message->resource == nullptr || message->message == nullptr) {
        return;
    }
    const char *iface = wl_resource_get_class(message->resource);
    if (iface == nullptr || std::strcmp(iface, "xdg_activation_v1") != 0 ||
        std::strcmp(message->message->name, "activate") != 0) {
        return;
    }

    auto *server = static_cast<BiomeServer *>(user_data);
    const char *token_str = message->arguments[0].s;
    auto *surface_resource = reinterpret_cast<wl_resource *>(message->arguments[1].o);
    if (server->activation.manager == nullptr || token_str == nullptr || surface_resource == nullptr) {
        return;
    }
    // Known tokens run through wlroots' request_activate immediately after this.
    if (wlr_xdg_activation_v1_find_token(server->activation.manager, token_str) != nullptr) {
        return;
    }

    wlr_surface *surface = wlr_surface_from_resource(surface_resource);
    BiomeToplevel *toplevel =
        surface != nullptr ? toplevel_from_xdg(wlr_xdg_toplevel_try_from_wlr_surface(surface)) : nullptr;
    if (toplevel != nullptr && surface->mapped) {
        set_toplevel_urgent(toplevel, true);
    }
}

} // namespace

void xdg_activation_init(BiomeServer *server) {
    server->activation.server = server;
    server->activation.manager = wlr_xdg_activation_v1_create(server->display);
    server->activation.new_token.notify = handle_new_token;
    wl_signal_add(&server->activation.manager->events.new_token, &server->activation.new_token);
    server->activation.request_activate.notify = handle_request_activate;
    wl_signal_add(&server->activation.manager->events.request_activate, &server->activation.request_activate);
    server->activation.protocol_logger =
        wl_display_add_protocol_logger(server->display, handle_protocol_message, server);
}

void xdg_activation_finish(BiomeServer *server) {
    if (server->activation.protocol_logger != nullptr) {
        wl_protocol_logger_destroy(server->activation.protocol_logger);
        server->activation.protocol_logger = nullptr;
    }
    wl_list_remove(&server->activation.new_token.link);
    wl_list_remove(&server->activation.request_activate.link);
}

std::string xdg_activation_issue_token(BiomeServer *server) {
    wlr_xdg_activation_token_v1 *token = wlr_xdg_activation_token_v1_create(server->activation.manager);
    if (token == nullptr) {
        return {};
    }
    attach_state(server, token, true);
    return wlr_xdg_activation_token_v1_get_name(token);
}

void xdg_activation_note_press(BiomeServer *server, wl_client *recipient) {
    if (recipient != server->activation.last_press_recipient || recipient == nullptr) {
        server->activation.press_recipient_changes++;
        server->activation.last_press_recipient = recipient;
    }
}
