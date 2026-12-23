// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/security.h"

#include "core/peer_sandbox.h"

namespace {

struct ClientTrustCache {
    wl_listener destroy = {};
    bool trusted = false;
};

void handle_client_trust_destroy(wl_listener *listener, void *data) {
    (void)data;
    ClientTrustCache *cache = wl_container_of(listener, cache, destroy);
    wl_list_remove(&cache->destroy.link);
    delete cache;
}

template <typename T>
bool matches_global(const wl_global *global, const T *mgr) {
    return mgr != nullptr && mgr->global == global;
}

bool is_privileged_global(const BiomeServer *server, const wl_global *global) {
    return
        // Screen & window capture
        matches_global(global, server->ftl.screencopy_manager) ||
        matches_global(global, server->ftl.capture_manager) ||
        matches_global(global, server->ftl.output_capture_source_manager) ||
        matches_global(global, server->ftl.toplevel_capture_source_manager) ||
        // Window & workspace management
        matches_global(global, server->ftl.ext_list) ||
        matches_global(global, server->ftl.manager) ||
        matches_global(global, server->ext_workspace.manager) ||
        // Unfocused clipboard
        matches_global(global, server->wlr_data_control) ||
        matches_global(global, server->ext_data_control) ||
        // Synthetic input
        matches_global(global, server->input.virtual_pointer_manager) ||
        matches_global(global, server->input.virtual_keyboard_manager) ||
        matches_global(global, server->text_input.input_method_manager) ||
        // Outputs, power, gamma & shell chrome
        matches_global(global, server->output_mgmt.manager) ||
        matches_global(global, server->output_power.manager) ||
        matches_global(global, server->gamma_manager) ||
        matches_global(global, server->layer.shell) ||
        matches_global(global, server->lock.manager) ||
        // Idle & sandbox minting
        matches_global(global, server->idle.notifier) ||
        matches_global(global, server->security.manager);
}

bool client_is_trusted(BiomeServer *server, const wl_client *client) {
    if (server->security.manager != nullptr &&
        wlr_security_context_manager_v1_lookup_client(server->security.manager, client) != nullptr) {
        return false;
    }

    auto *mutable_client = const_cast<wl_client *>(client);
    if (wl_listener *listener = wl_client_get_destroy_listener(mutable_client, handle_client_trust_destroy)) {
        ClientTrustCache *cache = wl_container_of(listener, cache, destroy);
        return cache->trusted;
    }

    pid_t pid = 0;
    wl_client_get_credentials(client, &pid, nullptr, nullptr);
    const bool trusted = peer_socket_is_trusted(wl_client_get_fd(mutable_client), pid);
    if (!trusted) {
        wlr_log(WLR_DEBUG, "security: withholding privileged globals from pid %d", static_cast<int>(pid));
    }

    auto *cache = new ClientTrustCache;
    cache->trusted = trusted;
    cache->destroy.notify = handle_client_trust_destroy;
    wl_client_add_destroy_listener(mutable_client, &cache->destroy);
    return trusted;
}

bool filter_global(const wl_client *client, const wl_global *global, void *data) {
    auto *server = static_cast<BiomeServer *>(data);
    wlr_xwayland *xwayland = server->xwayland.wlr;
    const bool is_xwayland = xwayland != nullptr && xwayland->server != nullptr &&
                             xwayland->server->client != nullptr &&
                             client == xwayland->server->client;

    if (xwayland != nullptr && matches_global(global, xwayland->shell_v1)) {
        return is_xwayland;
    }

    if (!is_privileged_global(server, global)) {
        return true;
    }
    if (is_xwayland) {
        return false;
    }
    return client_is_trusted(server, client);
}

} // namespace

void security_init(BiomeServer *server) {
    // Installed before any global is created so untrusted clients never see privileged globals.
    wl_display_set_global_filter(server->display, filter_global, server);
    server->security.manager = wlr_security_context_manager_v1_create(server->display);
}

void security_finish(BiomeServer *server) {
    wl_display_set_global_filter(server->display, nullptr, nullptr);
    server->security.manager = nullptr;
}
