// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/trigger.h"

#include <linux/input-event-codes.h>

#include <QByteArray>
#include <QStringList>

namespace {

bool is_ascii_printable(xkb_keysym_t sym) {
    const uint32_t cp = xkb_keysym_to_utf32(sym);
    return cp >= 0x20 && cp <= 0x7e;
}

bool is_non_ascii_char(xkb_keysym_t sym) {
    return xkb_keysym_to_utf32(sym) > 0x7e;
}

bool needs_latin_fallback(xkb_keysym_t translated, xkb_keysym_t level0) {
    return !is_ascii_printable(translated) && !is_ascii_printable(level0)
        && (is_non_ascii_char(translated) || is_non_ascii_char(level0));
}

} // namespace

std::optional<ParsedTrigger> parse_trigger(const QString &trigger) {
    const QStringList parts = trigger.split('+');
    for (const QString &part : parts) {
        if (part.isEmpty()) {
            return std::nullopt;
        }
    }

    // A trigger that's just a single recognized modifier name on its own
    // (no other modifiers, no key) is a bare-tap trigger - e.g. forest's
    // Meta-only "Show menu" binding, which XGrabKey could express directly
    // but the shortcuts-spec grammar has no dedicated syntax for.
    // XKB_KEY_NoSymbol is the sentinel handle_modifier_tap() checks for.
    if (parts.size() == 1) {
        if (parts[0] == "CTRL") {
            return ParsedTrigger{WLR_MODIFIER_CTRL, XKB_KEY_NoSymbol};
        } else if (parts[0] == "ALT") {
            return ParsedTrigger{WLR_MODIFIER_ALT, XKB_KEY_NoSymbol};
        } else if (parts[0] == "SHIFT") {
            return ParsedTrigger{WLR_MODIFIER_SHIFT, XKB_KEY_NoSymbol};
        } else if (parts[0] == "LOGO") {
            return ParsedTrigger{WLR_MODIFIER_LOGO, XKB_KEY_NoSymbol};
        } else if (parts[0] == "NUM") {
            return ParsedTrigger{WLR_MODIFIER_MOD2, XKB_KEY_NoSymbol};
        }
    }

    uint32_t modmask = 0;
    for (qsizetype i = 0; i < parts.size() - 1; i++) {
        const QString &mod = parts[i];
        if (mod == "CTRL") {
            modmask |= WLR_MODIFIER_CTRL;
        } else if (mod == "ALT") {
            modmask |= WLR_MODIFIER_ALT;
        } else if (mod == "SHIFT") {
            modmask |= WLR_MODIFIER_SHIFT;
        } else if (mod == "LOGO") {
            modmask |= WLR_MODIFIER_LOGO;
        } else if (mod == "NUM") {
            modmask |= WLR_MODIFIER_MOD2;
        } else {
            return std::nullopt;
        }
    }

    const QByteArray key_name = parts.last().toUtf8();
    xkb_keysym_t keysym = xkb_keysym_from_name(key_name.constData(), XKB_KEYSYM_CASE_INSENSITIVE);
    if (keysym == XKB_KEY_NoSymbol) {
        return std::nullopt;
    }

    return ParsedTrigger{modmask, xkb_keysym_to_lower(keysym)};
}

xkb_keysym_t evdev_fallback_keysym(uint32_t evdev_keycode) {
    switch (evdev_keycode) {
    case KEY_GRAVE: return XKB_KEY_grave;
    case KEY_1: return XKB_KEY_1;
    case KEY_2: return XKB_KEY_2;
    case KEY_3: return XKB_KEY_3;
    case KEY_4: return XKB_KEY_4;
    case KEY_5: return XKB_KEY_5;
    case KEY_6: return XKB_KEY_6;
    case KEY_7: return XKB_KEY_7;
    case KEY_8: return XKB_KEY_8;
    case KEY_9: return XKB_KEY_9;
    case KEY_0: return XKB_KEY_0;
    case KEY_MINUS: return XKB_KEY_minus;
    case KEY_EQUAL: return XKB_KEY_equal;
    case KEY_Q: return XKB_KEY_q;
    case KEY_W: return XKB_KEY_w;
    case KEY_E: return XKB_KEY_e;
    case KEY_R: return XKB_KEY_r;
    case KEY_T: return XKB_KEY_t;
    case KEY_Y: return XKB_KEY_y;
    case KEY_U: return XKB_KEY_u;
    case KEY_I: return XKB_KEY_i;
    case KEY_O: return XKB_KEY_o;
    case KEY_P: return XKB_KEY_p;
    case KEY_LEFTBRACE: return XKB_KEY_bracketleft;
    case KEY_RIGHTBRACE: return XKB_KEY_bracketright;
    case KEY_BACKSLASH: return XKB_KEY_backslash;
    case KEY_A: return XKB_KEY_a;
    case KEY_S: return XKB_KEY_s;
    case KEY_D: return XKB_KEY_d;
    case KEY_F: return XKB_KEY_f;
    case KEY_G: return XKB_KEY_g;
    case KEY_H: return XKB_KEY_h;
    case KEY_J: return XKB_KEY_j;
    case KEY_K: return XKB_KEY_k;
    case KEY_L: return XKB_KEY_l;
    case KEY_SEMICOLON: return XKB_KEY_semicolon;
    case KEY_APOSTROPHE: return XKB_KEY_apostrophe;
    case KEY_Z: return XKB_KEY_z;
    case KEY_X: return XKB_KEY_x;
    case KEY_C: return XKB_KEY_c;
    case KEY_V: return XKB_KEY_v;
    case KEY_B: return XKB_KEY_b;
    case KEY_N: return XKB_KEY_n;
    case KEY_M: return XKB_KEY_m;
    case KEY_COMMA: return XKB_KEY_comma;
    case KEY_DOT: return XKB_KEY_period;
    case KEY_SLASH: return XKB_KEY_slash;
    default: return XKB_KEY_NoSymbol;
    }
}

xkb_keysym_t latin_fallback_keysym(xkb_keymap *keymap, xkb_layout_index_t active_layout,
        uint32_t evdev_keycode, xkb_keysym_t translated, xkb_keysym_t level0) {
    if (!needs_latin_fallback(translated, level0)) {
        return XKB_KEY_NoSymbol;
    }
    if (keymap != nullptr) {
        const xkb_layout_index_t num_layouts = xkb_keymap_num_layouts(keymap);
        const xkb_keycode_t xkb_keycode = evdev_keycode + 8;
        for (xkb_layout_index_t i = 0; i < num_layouts; ++i) {
            if (i == active_layout) {
                continue;
            }
            const xkb_keysym_t *syms = nullptr;
            if (xkb_keymap_key_get_syms_by_level(keymap, xkb_keycode, i, 0, &syms) > 0
                    && is_ascii_printable(syms[0])) {
                return xkb_keysym_to_lower(syms[0]);
            }
        }
    }
    return evdev_fallback_keysym(evdev_keycode);
}

bool trigger_matches(const ParsedTrigger &trigger, xkb_keysym_t translated, xkb_keysym_t level0,
        uint32_t modifiers, xkb_keysym_t fallback) {
    if (trigger.keysym == XKB_KEY_NoSymbol
        || trigger.modmask != (modifiers & kMatchableModifierMask)) {
        return false;
    }
    if (trigger.keysym == xkb_keysym_to_lower(translated)
        || trigger.keysym == xkb_keysym_to_lower(level0)) {
        return true;
    }
    return fallback != XKB_KEY_NoSymbol
        && needs_latin_fallback(translated, level0)
        && trigger.keysym == xkb_keysym_to_lower(fallback);
}

bool trigger_allowed(const ParsedTrigger &trigger) {
    if (trigger.keysym == XKB_KEY_NoSymbol
        || (trigger.modmask & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO))) {
        return true;
    }
    const xkb_keysym_t sym = trigger.keysym;
    return (sym >= XKB_KEY_F1 && sym <= XKB_KEY_F35) || (sym >= 0x1008FF00 && sym <= 0x1008FFFF)
        || sym == XKB_KEY_Print || sym == XKB_KEY_Pause || sym == XKB_KEY_Break
        || sym == XKB_KEY_Sys_Req;
}

QString describe_trigger(const ParsedTrigger &trigger) {
    QStringList parts;
    if (trigger.modmask & WLR_MODIFIER_CTRL) {
        parts << QStringLiteral("Ctrl");
    }
    if (trigger.modmask & WLR_MODIFIER_ALT) {
        parts << QStringLiteral("Alt");
    }
    if (trigger.modmask & WLR_MODIFIER_SHIFT) {
        parts << QStringLiteral("Shift");
    }
    if (trigger.modmask & WLR_MODIFIER_LOGO) {
        parts << QStringLiteral("Meta");
    }
    if (trigger.modmask & WLR_MODIFIER_MOD2) {
        parts << QStringLiteral("Num");
    }

    if (trigger.keysym == XKB_KEY_NoSymbol) {
        return parts.join('+') + QStringLiteral(" (tap)");
    }

    char name[64];
    if (xkb_keysym_get_name(trigger.keysym, name, sizeof(name)) > 0) {
        parts << QString::fromUtf8(name);
    }
    return parts.join('+');
}

uint32_t modifier_bit_for_keysym(xkb_keysym_t sym) {
    switch (sym) {
    case XKB_KEY_Shift_L:
    case XKB_KEY_Shift_R:
        return WLR_MODIFIER_SHIFT;
    case XKB_KEY_Control_L:
    case XKB_KEY_Control_R:
        return WLR_MODIFIER_CTRL;
    case XKB_KEY_Alt_L:
    case XKB_KEY_Alt_R:
        return WLR_MODIFIER_ALT;
    case XKB_KEY_Super_L:
    case XKB_KEY_Super_R:
        return WLR_MODIFIER_LOGO;
    default:
        return 0;
    }
}

void ModifierTap::interrupt(bool consumed) {
    if (candidate != 0) {
        interrupted = true;
        forwarded |= !consumed;
    }
}

ModifierTap::Result ModifierTap::step(xkb_keysym_t sym, uint32_t modifiers, bool pressed, bool consumed) {
    // wlroots emits the key before applying it to xkb_state, so patch in this key's own bit.
    const uint32_t own_bit = modifier_bit_for_keysym(sym);
    uint32_t mods = modifiers & kMatchableModifierMask;
    if (own_bit != 0) {
        mods = pressed ? (mods | own_bit) : (mods & ~own_bit);
    }

    if (pressed) {
        if (own_bit != 0 && mods != 0 && (mods & (mods - 1)) == 0) {
            // This modifier's own press, held alone: (re)arm.
            *this = ModifierTap{mods, false, false};
        } else if (candidate != 0) {
            // Another key or modifier mid-hold: a combo, not a tap.
            interrupt(consumed);
        }
        return {};
    }
    if (own_bit == 0) {
        return {};
    }

    const ModifierTap held = *this;
    if (mods == 0) {
        *this = ModifierTap{}; // the hold is over, fired or not
    }
    if (held.candidate != 0 && !held.interrupted && mods == 0) {
        return {held.candidate, false};
    }
    // If every interrupting key was swallowed (e.g. Alt+Tab) the client saw a
    // lone modifier press; swallow its release too so it doesn't read a tap.
    return {0, held.candidate != 0 && held.interrupted && !held.forwarded && mods == 0};
}
