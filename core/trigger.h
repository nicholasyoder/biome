// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Shortcuts-spec trigger parsing/formatting, split from keybindings.h so it
// can be unit-tested without the compositor.

#pragma once

#include <QString>

#include <optional>

// Not core/wlroots.hpp: this only needs the WLR_MODIFIER_* constants, and the
// full wrapper drags in generated protocol headers the unit test lacks.
#ifndef WLR_USE_UNSTABLE
#define WLR_USE_UNSTABLE
#endif
extern "C" {
#include <wlr/types/wlr_keyboard.h>
}
#include <xkbcommon/xkbcommon.h>

// A trigger parsed from the shortcuts-spec grammar
// (https://specifications.freedesktop.org/shortcuts/latest/): modifiers
// CTRL/ALT/SHIFT/NUM/LOGO (matched against WLR_MODIFIER_*), '+'-joined,
// followed by a key name resolved via xkb_keysym_from_name() - e.g.
// "CTRL+ALT+Return". NUM parses successfully (WLR_MODIFIER_MOD2) but isn't
// currently honored at match time - see keybindings.cpp's
// kMatchableModifierMask comment.
//
// keysym == XKB_KEY_NoSymbol is a sentinel for a bare-modifier ("tap")
// trigger - a trigger string that's just a single recognized modifier name
// on its own, e.g. "LOGO" for forest's Meta-only "Show menu" binding, which
// the shortcuts-spec grammar has no dedicated syntax for. Matched by
// handle_modifier_tap() (keybindings.h), not trigger_matches().
struct ParsedTrigger {
    uint32_t modmask = 0;
    xkb_keysym_t keysym = XKB_KEY_NoSymbol;
};

// Key names are lowercased at parse ("CTRL+A" == "CTRL+a"); empty parts
// ("CTRL+", "A++b") are rejected.
std::optional<ParsedTrigger> parse_trigger(const QString &trigger);

// Modifiers a trigger can require. Caps Lock/Mod3/Mod5 are always ignored;
// NUM parses but isn't matched, so NumLock can't silently unbind shortcuts.
constexpr uint32_t kMatchableModifierMask =
    WLR_MODIFIER_SHIFT | WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO;

// `translated` is the key's keysym under the current modifiers, `level0` its
// unshifted one, and `fallback` an optional Latin fallback for non-Latin
// layouts (from latin_fallback_keysym()).
bool trigger_matches(const ParsedTrigger &trigger, xkb_keysym_t translated, xkb_keysym_t level0,
    uint32_t modifiers, xkb_keysym_t fallback = XKB_KEY_NoSymbol);

// Maps a Linux evdev keycode to its US-QWERTY level-0 keysym (or NoSymbol).
xkb_keysym_t evdev_fallback_keysym(uint32_t evdev_keycode);

// Returns a Latin fallback keysym when translated/level0 are non-ASCII
// characters: prefers the first other Latin layout in `keymap`, else falls
// back to evdev_fallback_keysym(). Returns NoSymbol for ASCII or special keys.
xkb_keysym_t latin_fallback_keysym(xkb_keymap *keymap, xkb_layout_index_t active_layout,
    uint32_t evdev_keycode, xkb_keysym_t translated, xkb_keysym_t level0);

// Bare-key policy for portal binds: a keyed trigger needs a non-Shift
// modifier unless it is an F-key, XF86* or Print/Pause/Break/Sys_Req.
// Bare-modifier taps are always allowed.
bool trigger_allowed(const ParsedTrigger &trigger);

// Human-readable form for the portal's `trigger_description`, e.g.
// "Ctrl+Alt+Return"; a bare-modifier trigger reads "Meta (tap)".
QString describe_trigger(const ParsedTrigger &trigger);

// The single kMatchableModifierMask bit a modifier keysym maps to; 0 otherwise.
uint32_t modifier_bit_for_keysym(xkb_keysym_t sym);

// Bare-modifier ("tap") detector, fed every key press and release. A lone
// matchable modifier pressed and released with no other key between fires.
struct ModifierTap {
    uint32_t candidate = 0; // the lone modifier held; 0 = none
    bool interrupted = false; // another key went down during the hold
    bool forwarded = false; // one of those keys reached the client

    struct Result {
        uint32_t fire = 0; // modifier bit of a completed tap
        bool swallow = false; // hide this release from the client
    };
    // `modifiers` is the mask before this event; `consumed`: Biome swallowed this press.
    Result step(xkb_keysym_t sym, uint32_t modifiers, bool pressed, bool consumed);
    // A pointer press mid-hold also makes it a combo; consumed as in step().
    void interrupt(bool consumed);
};
