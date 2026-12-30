// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/keybindings.h"

#include "core/config.h"
#include "core/keybinding_table.h"
#include "desktop/decoration_bridge.h"
#include "desktop/layer_shell.h"
#include "desktop/switcher.h"
#include "desktop/toplevel.h"
#include "desktop/window_menu.h"
#include "desktop/workspace.h"

#include <QStringList>

#include <algorithm>
#include <string>
#include <vector>

namespace {

struct PortalBinding {
    QString owner;
    BiomeKeybinding binding;
    std::function<void()> release;
};

// A physical key currently held down whose press Biome swallowed. Portal
// bindings attach an owner and release callback (cleared if the session ends
// mid-hold; the entry stays so the release is still swallowed).
struct HeldBinding {
    wlr_keyboard *keyboard;
    uint32_t keycode;
    QString owner;
    std::function<void()> release;
};

} // namespace

struct BiomeKeys {
    std::vector<BiomeKeybinding> builtin;
    std::vector<PortalBinding> portal;
    std::vector<HeldBinding> held; // swallowed keys still down
    ModifierTap tap;
};

void keybindings_init(BiomeServer *server) {
    server->keys = new BiomeKeys;
    keybindings_reload(server, biome_config());
}

void keybindings_finish(BiomeServer *server) {
    delete server->keys;
    server->keys = nullptr;
}

namespace {

bool shortcuts_inhibited(BiomeServer *server) {
    if (server->input.shortcuts_inhibit == nullptr || server->seat == nullptr ||
            server->switcher.active || window_menu_active(server)) {
        return false;
    }
    wlr_surface *focused = server->seat->keyboard_state.focused_surface;
    if (focused == nullptr || !focused->mapped) {
        return false;
    }
    wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor;
    wl_list_for_each(inhibitor, &server->input.shortcuts_inhibit->inhibitors, link) {
        if (inhibitor->active && inhibitor->seat == server->seat &&
                inhibitor->surface == focused) {
            return true;
        }
    }
    return false;
}

} // namespace

bool shortcuts_suppressed(BiomeServer *server) {
    if (server->session_locked) {
        return true;
    }
    wlr_surface *exclusive = layer_shell_exclusive_focus(server);
    if (exclusive != nullptr) {
        wlr_layer_surface_v1 *layer = wlr_layer_surface_v1_try_from_wlr_surface(exclusive);
        if (layer != nullptr && layer->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY) {
            return true;
        }
    }
    return shortcuts_inhibited(server);
}

namespace {

// Alt-Tab/Alt-Shift-Tab and Esc-to-cancel. Not a KeyAction:
// it spans a whole Alt-hold, and xkb turns Shift+Tab into ISO_Left_Tab.
bool handle_switcher_key(BiomeServer *server, xkb_keysym_t sym, uint32_t modifiers) {
    if (server->switcher.active && sym == XKB_KEY_Escape) {
        switcher_cancel(server);
        return true;
    }
    if (!(modifiers & WLR_MODIFIER_ALT)) {
        return false;
    }
    if (sym != XKB_KEY_Tab && sym != XKB_KEY_ISO_Left_Tab) {
        return false;
    }
    // Nothing to switch to while an exclusive layer surface holds focus.
    if (layer_shell_exclusive_focus(server) != nullptr) {
        return false;
    }
    switcher_cycle(server, (modifiers & WLR_MODIFIER_SHIFT) || sym == XKB_KEY_ISO_Left_Tab);
    return true;
}

bool swallowed_key_held(BiomeServer *server, wlr_keyboard *keyboard, uint32_t keycode) {
    for (const HeldBinding &entry : server->keys->held) {
        if (entry.keyboard == keyboard && entry.keycode == keycode) {
            return true;
        }
    }
    return false;
}

// Idempotent: key repeat re-reports the same press.
void record_swallowed(BiomeServer *server, wlr_keyboard *keyboard, uint32_t keycode,
        const QString &owner = QString(), std::function<void()> release = nullptr) {
    if (!swallowed_key_held(server, keyboard, keycode)) {
        server->keys->held.push_back(HeldBinding{keyboard, keycode, owner, std::move(release)});
    }
}

void erase_swallowed(BiomeServer *server, wlr_keyboard *keyboard, uint32_t keycode) {
    std::vector<HeldBinding> &held = server->keys->held;
    held.erase(
        std::remove_if(held.begin(), held.end(), [keyboard, keycode](const HeldBinding &entry) {
            return entry.keyboard == keyboard && entry.keycode == keycode;
        }),
        held.end());
}

void switch_workspace_with_window(BiomeServer *server, int target) {
    BiomeToplevel *activated = server->activated_toplevel;
    if (activated != nullptr && activated->workspace == server->active_workspace) {
        move_toplevel_to_workspace(activated, target);
    }
    switch_workspace(server, target);
}

// False (key goes to the client) if no window is active, e.g. a panel has focus.
bool run_window_action(BiomeServer *server, KeyAction action) {
    // Alt-Tab's highlighted window isn't the active one yet; swallow.
    if (server->switcher.active) {
        return true;
    }
    const bool menu_was_open = window_menu_active(server);
    window_menu_close(server);
    BiomeToplevel *toplevel = server->activated_toplevel;
    if (toplevel == nullptr) {
        return false;
    }
    if (action == KeyAction::Close) {
        close_toplevel(toplevel);
        return true;
    }
    if (action == KeyAction::WindowMenu) {
        if (!menu_was_open) {
            open_window_menu(toplevel);
        }
        return true;
    }
    if (toplevel->fullscreen) {
        return true;
    }
    switch (action) {
    case KeyAction::Maximize: set_toplevel_maximized(toplevel, true); break;
    case KeyAction::RestoreOrMinimize:
        if (toplevel->maximized) {
            set_toplevel_maximized(toplevel, false);
        } else if (toplevel->snap.active()) {
            set_toplevel_snapped(toplevel, SnapZone::None);
        } else {
            set_toplevel_minimized(toplevel, true);
        }
        break;
    case KeyAction::SnapLeft: set_toplevel_snapped(toplevel, SnapZone::Left); break;
    case KeyAction::SnapRight: set_toplevel_snapped(toplevel, SnapZone::Right); break;
    case KeyAction::SnapTop: set_toplevel_snapped(toplevel, SnapZone::TopHalf); break;
    case KeyAction::SnapBottom: set_toplevel_snapped(toplevel, SnapZone::BottomHalf); break;
    case KeyAction::SnapTopLeft: set_toplevel_snapped(toplevel, SnapZone::TopLeft); break;
    case KeyAction::SnapTopRight: set_toplevel_snapped(toplevel, SnapZone::TopRight); break;
    case KeyAction::SnapBottomLeft: set_toplevel_snapped(toplevel, SnapZone::BottomLeft); break;
    case KeyAction::SnapBottomRight: set_toplevel_snapped(toplevel, SnapZone::BottomRight); break;
    case KeyAction::SnapLeftThird: set_toplevel_snapped(toplevel, SnapZone::LeftThird); break;
    case KeyAction::SnapCenterThird: set_toplevel_snapped(toplevel, SnapZone::CenterThird); break;
    case KeyAction::SnapRightThird: set_toplevel_snapped(toplevel, SnapZone::RightThird); break;
    case KeyAction::SnapLeftTwoThirds: set_toplevel_snapped(toplevel, SnapZone::LeftTwoThirds); break;
    case KeyAction::SnapRightTwoThirds: set_toplevel_snapped(toplevel, SnapZone::RightTwoThirds); break;
    default: break;
    }
    return true;
}

bool run_action(BiomeServer *server, KeyAction action) {
    const int workspace = server->active_workspace;
    switch (action) {
    case KeyAction::WorkspacePrevious: switch_workspace(server, workspace - 1); return true;
    case KeyAction::WorkspaceNext: switch_workspace(server, workspace + 1); return true;
    case KeyAction::MoveToWorkspacePrevious: switch_workspace_with_window(server, workspace - 1); return true;
    case KeyAction::MoveToWorkspaceNext: switch_workspace_with_window(server, workspace + 1); return true;
    case KeyAction::Workspace1: switch_workspace(server, 0); return true;
    case KeyAction::Workspace2: switch_workspace(server, 1); return true;
    case KeyAction::Workspace3: switch_workspace(server, 2); return true;
    case KeyAction::Workspace4: switch_workspace(server, 3); return true;
    default: return run_window_action(server, action);
    }
}

} // namespace

void keybindings_reload(BiomeServer *server, const BiomeConfig &config) {
    std::vector<BiomeKeybinding> &builtin = server->keys->builtin;
    builtin.clear();
#ifdef BIOME_DEV_BUILD
    // Ends the whole session; dev builds only.
    builtin.push_back({ParsedTrigger{WLR_MODIFIER_ALT, XKB_KEY_Escape}, [](BiomeServer *server, uint32_t) {
        wl_display_terminate(server->display);
        return true;
    }});
#endif
    for (const ActionBinding &binding : resolve_keybindings(config)) {
        builtin.push_back({binding.trigger, [action = binding.action](BiomeServer *server, uint32_t) {
            return run_action(server, action);
        }});
    }
}

void interrupt_modifier_tap(BiomeServer *server, bool consumed) {
    server->keys->tap.interrupt(consumed);
}

bool handle_key_press(BiomeServer *server, wlr_keyboard *keyboard, uint32_t keycode,
        xkb_keysym_t sym, xkb_keysym_t level0, xkb_keysym_t fallback, uint32_t modifiers) {
    // Ctrl-Alt-F1..F12: hand VT switching back to the session/kernel. Taking
    // over a KMS/DRM session puts the console in graphics mode, so the
    // compositor has to notice these and call wlr_session_change_vt() itself.
    // No-op (but still swallowed) on nested backends, which have no session.
    if (sym >= XKB_KEY_XF86Switch_VT_1 && sym <= XKB_KEY_XF86Switch_VT_12) {
        if (server->session != nullptr) {
            unsigned vt = static_cast<unsigned>(sym - XKB_KEY_XF86Switch_VT_1 + 1);
            wlr_session_change_vt(server->session, vt);
        }
        record_swallowed(server, keyboard, keycode);
        return true;
    }

    // Suppress non-VT shortcuts while locked or under an exclusive overlay so
    // keystrokes go to the lock screen / modal prompt. Keep swallowing repeats
    // of a key already held from before suppression began.
    if (shortcuts_suppressed(server)) {
        return swallowed_key_held(server, keyboard, keycode);
    }

    if (handle_switcher_key(server, sym, modifiers)) {
        record_swallowed(server, keyboard, keycode);
        return true;
    }

    // Repeat of a press already swallowed (held shortcut, or Tab after Alt came
    // up): don't re-fire bindings or strand the client with an unpaired press.
    if (swallowed_key_held(server, keyboard, keycode)) {
        return true;
    }

    // Exact keysym/level0 match wins over Latin fallback; built-ins win over portal bindings.
    auto dispatch = [&](xkb_keysym_t fb) {
        for (const BiomeKeybinding &entry : server->keys->builtin) {
            if (trigger_matches(entry.trigger, sym, level0, modifiers, fb)) {
                // Record before invoke so synchronous focus changes (workspace
                // switch) omit this key in keys_for_enter().
                record_swallowed(server, keyboard, keycode);
                if (!entry.invoke(server, modifiers)) {
                    erase_swallowed(server, keyboard, keycode);
                    return false;
                }
                return true;
            }
        }
        for (const PortalBinding &entry : server->keys->portal) {
            if (trigger_matches(entry.binding.trigger, sym, level0, modifiers, fb)) {
                if (!entry.binding.invoke(server, modifiers)) {
                    return false;
                }
                record_swallowed(server, keyboard, keycode, entry.owner, entry.release);
                return true;
            }
        }
        return false;
    };

    if (dispatch(XKB_KEY_NoSymbol)) {
        return true;
    }
    return fallback != XKB_KEY_NoSymbol && dispatch(fallback);
}

bool handle_key_release(BiomeServer *server, wlr_keyboard *keyboard, uint32_t keycode) {
    std::vector<HeldBinding> released;
    std::vector<HeldBinding> &held = server->keys->held;
    for (auto it = held.begin(); it != held.end();) {
        if (it->keyboard == keyboard && it->keycode == keycode) {
            released.push_back(std::move(*it));
            it = held.erase(it);
        } else {
            ++it;
        }
    }
    for (const HeldBinding &entry : released) {
        if (entry.release) {
            entry.release();
        }
    }
    return !released.empty();
}

bool handle_modifier_tap(BiomeServer *server, xkb_keysym_t sym, uint32_t modifiers, bool pressed,
        bool consumed) {
    if (shortcuts_suppressed(server)) {
        server->keys->tap = ModifierTap{};
        return false;
    }
    const ModifierTap::Result step = server->keys->tap.step(sym, modifiers, pressed, consumed);
    if (step.fire == 0) {
        return step.swallow;
    }
    const uint32_t candidate = step.fire;
    for (const PortalBinding &entry : server->keys->portal) {
        if (entry.binding.trigger.keysym == XKB_KEY_NoSymbol && entry.binding.trigger.modmask == candidate) {
            if (!entry.binding.invoke(server, modifiers)) {
                return false;
            }
            if (entry.release) {
                entry.release();
            }
            return true;
        }
    }
    return false;
}

void release_keyboard_bindings(BiomeServer *server, wlr_keyboard *keyboard) {
    std::vector<HeldBinding> released;
    std::vector<HeldBinding> &held = server->keys->held;
    for (auto it = held.begin(); it != held.end();) {
        if (it->keyboard == keyboard) {
            released.push_back(std::move(*it));
            it = held.erase(it);
        } else {
            ++it;
        }
    }
    for (const HeldBinding &entry : released) {
        if (entry.release) {
            entry.release();
        }
    }
}

void record_swallowed_key(BiomeServer *server, wlr_keyboard *keyboard, uint32_t keycode) {
    record_swallowed(server, keyboard, keycode);
}

size_t keys_for_enter(BiomeServer *server, wlr_keyboard *keyboard, uint32_t keycodes[WLR_KEYBOARD_KEYS_CAP]) {
    if (keyboard == nullptr) {
        return 0;
    }
    size_t count = 0;
    for (size_t i = 0; i < keyboard->num_keycodes; i++) {
        if (!swallowed_key_held(server, keyboard, keyboard->keycodes[i])) {
            keycodes[count++] = keyboard->keycodes[i];
        }
    }
    return count;
}

void add_portal_keybinding(BiomeServer *server, const QString &owner, ParsedTrigger trigger,
        std::function<bool(BiomeServer *, uint32_t)> invoke, std::function<void()> release) {
    server->keys->portal.push_back(
        PortalBinding{owner, BiomeKeybinding{trigger, std::move(invoke)}, std::move(release)});
}

void remove_session_keybindings(BiomeServer *server, const QString &owner) {
    for (HeldBinding &entry : server->keys->held) {
        if (entry.owner == owner && entry.release) {
            std::function<void()> release = std::move(entry.release);
            entry.release = nullptr;
            release();
        }
    }

    std::vector<PortalBinding> &bindings = server->keys->portal;
    bindings.erase(
        std::remove_if(bindings.begin(), bindings.end(),
            [&owner](const PortalBinding &entry) { return entry.owner == owner; }),
        bindings.end());
}

bool trigger_in_use(BiomeServer *server, const ParsedTrigger &trigger) {
    if (trigger_reserved(trigger)) {
        return true;
    }
    const auto same = [&](const ParsedTrigger &other) {
        return other.keysym == trigger.keysym
            && (other.modmask & kMatchableModifierMask) == (trigger.modmask & kMatchableModifierMask);
    };
    for (const BiomeKeybinding &entry : server->keys->builtin) {
        if (same(entry.trigger)) {
            return true;
        }
    }
    for (const PortalBinding &entry : server->keys->portal) {
        if (same(entry.binding.trigger)) {
            return true;
        }
    }
    return false;
}
