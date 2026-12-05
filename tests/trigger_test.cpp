// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/trigger.h"

#include <linux/input-event-codes.h>

#include <cstdio>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

QString roundtrip(const char *trigger) {
    const auto parsed = parse_trigger(QString::fromLatin1(trigger));
    return parsed ? describe_trigger(*parsed) : QStringLiteral("<unparseable>");
}

// Feeds (sym, pressed, consumed) events, tracking the modifier mask the way
// wlroots reports it (before the event is applied).
struct TapSequence {
    ModifierTap tap;
    uint32_t mods = 0;
    ModifierTap::Result key(xkb_keysym_t sym, bool pressed, bool consumed = false) {
        ModifierTap::Result r = tap.step(sym, mods, pressed, consumed);
        uint32_t bit = modifier_bit_for_keysym(sym);
        mods = pressed ? (mods | bit) : (mods & ~bit);
        return r;
    }
};

void test_modifier_tap() {
    {
        TapSequence s;
        expect(s.key(XKB_KEY_Super_L, true).fire == 0, "tap: press doesn't fire");
        expect(s.key(XKB_KEY_Super_L, false).fire == WLR_MODIFIER_LOGO, "tap: release fires");
    }
    {
        TapSequence s;
        s.key(XKB_KEY_Super_L, true);
        s.key(XKB_KEY_c, true);
        s.key(XKB_KEY_c, false);
        ModifierTap::Result r = s.key(XKB_KEY_Super_L, false);
        expect(r.fire == 0 && !r.swallow, "combo: forwarded key, release forwarded");
    }
    {
        TapSequence s;
        s.key(XKB_KEY_Alt_L, true);
        s.key(XKB_KEY_Tab, true, true);
        s.key(XKB_KEY_Tab, false);
        ModifierTap::Result r = s.key(XKB_KEY_Alt_L, false);
        expect(r.fire == 0 && r.swallow, "combo: swallowed key, release swallowed");
    }
    {
        TapSequence s;
        s.key(XKB_KEY_Control_L, true);
        s.key(XKB_KEY_Shift_L, true);
        expect(s.key(XKB_KEY_Shift_L, false).fire == 0, "two modifiers: first release");
        expect(s.key(XKB_KEY_Control_L, false).fire == 0, "two modifiers: no tap");
        s.key(XKB_KEY_Control_L, true);
        expect(s.key(XKB_KEY_Control_L, false).fire == WLR_MODIFIER_CTRL, "rearmed after a combo");
    }
    {
        TapSequence s;
        expect(s.key(XKB_KEY_a, false).fire == 0, "non-modifier release ignored");
    }
}

void test_non_latin_fallback() {
    expect(evdev_fallback_keysym(KEY_L) == XKB_KEY_l, "evdev KEY_L -> l");
    expect(evdev_fallback_keysym(KEY_2) == XKB_KEY_2, "evdev KEY_2 -> 2");
    expect(evdev_fallback_keysym(KEY_LEFTBRACE) == XKB_KEY_bracketleft, "evdev KEY_LEFTBRACE -> [");
    expect(evdev_fallback_keysym(KEY_ENTER) == XKB_KEY_NoSymbol, "evdev KEY_ENTER has no fallback");
    expect(evdev_fallback_keysym(KEY_F1) == XKB_KEY_NoSymbol, "evdev KEY_F1 has no fallback");

    // Null keymap falls back to physical US-QWERTY evdev mapping for non-Latin chars only.
    expect(latin_fallback_keysym(nullptr, 0, KEY_L, XKB_KEY_Cyrillic_de, XKB_KEY_Cyrillic_de) == XKB_KEY_l,
        "null keymap Cyrillic_de -> l");
    expect(latin_fallback_keysym(nullptr, 0, KEY_Z, XKB_KEY_y, XKB_KEY_y) == XKB_KEY_NoSymbol,
        "ASCII letter does not fall back");
    expect(latin_fallback_keysym(nullptr, 0, KEY_ENTER, XKB_KEY_Return, XKB_KEY_Return) == XKB_KEY_NoSymbol,
        "special key does not fall back");

    xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    expect(ctx != nullptr, "xkb_context_new");
    if (ctx != nullptr) {
        auto compile = [ctx](const char *layout) {
            xkb_rule_names names{};
            names.layout = layout;
            return xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        };

        // Pure Russian layout: falls back to physical evdev US-QWERTY keysym.
        if (xkb_keymap *ru = compile("ru")) {
            const xkb_keysym_t *syms = nullptr;
            expect(xkb_keymap_key_get_syms_by_level(ru, KEY_L + 8, 0, 0, &syms) > 0, "ru KEY_L sym");
            expect(latin_fallback_keysym(ru, 0, KEY_L, syms[0], syms[0]) == XKB_KEY_l,
                "pure ru KEY_L falls back to l");
            expect(xkb_keymap_key_get_syms_by_level(ru, KEY_2 + 8, 0, 0, &syms) > 0, "ru KEY_2 sym");
            expect(latin_fallback_keysym(ru, 0, KEY_2, syms[0], syms[0]) == XKB_KEY_NoSymbol,
                "ru KEY_2 is already ASCII");
            xkb_keymap_unref(ru);
        }

        // Multi-layout German + Russian: prefers primary German layout over QWERTY.
        if (xkb_keymap *de_ru = compile("de,ru")) {
            const xkb_keysym_t *syms = nullptr;
            expect(xkb_keymap_key_get_syms_by_level(de_ru, KEY_Z + 8, 1, 0, &syms) > 0, "de,ru KEY_Z on ru");
            expect(latin_fallback_keysym(de_ru, 1, KEY_Z, syms[0], syms[0]) == XKB_KEY_y,
                "de,ru active ru KEY_Z falls back to German y");
            expect(xkb_keymap_key_get_syms_by_level(de_ru, KEY_Y + 8, 1, 0, &syms) > 0, "de,ru KEY_Y on ru");
            expect(latin_fallback_keysym(de_ru, 1, KEY_Y, syms[0], syms[0]) == XKB_KEY_z,
                "de,ru active ru KEY_Y falls back to German z");
            // When German itself is active, no fallback overrides QWERTZ letters.
            expect(xkb_keymap_key_get_syms_by_level(de_ru, KEY_Z + 8, 0, 0, &syms) > 0, "de,ru KEY_Z on de");
            expect(latin_fallback_keysym(de_ru, 0, KEY_Z, syms[0], syms[0]) == XKB_KEY_NoSymbol,
                "de,ru active de KEY_Z does not fall back");
            xkb_keymap_unref(de_ru);
        }

        // Greek layout: falls back to physical evdev US-QWERTY keysym.
        if (xkb_keymap *gr = compile("gr")) {
            const xkb_keysym_t *syms = nullptr;
            expect(xkb_keymap_key_get_syms_by_level(gr, KEY_L + 8, 0, 0, &syms) > 0, "gr KEY_L sym");
            expect(latin_fallback_keysym(gr, 0, KEY_L, syms[0], syms[0]) == XKB_KEY_l,
                "pure gr KEY_L falls back to l");
            xkb_keymap_unref(gr);
        }
        xkb_context_unref(ctx);
    }

    const auto mf = [](const char *t, xkb_keysym_t translated, xkb_keysym_t level0,
                       uint32_t mods, xkb_keysym_t fallback) {
        return trigger_matches(*parse_trigger(QString::fromLatin1(t)), translated, level0, mods, fallback);
    };
    expect(mf("LOGO+l", XKB_KEY_Cyrillic_de, XKB_KEY_Cyrillic_de, WLR_MODIFIER_LOGO, XKB_KEY_l),
        "non-Latin matches via fallback");
    expect(mf("LOGO+l", XKB_KEY_Cyrillic_DE, XKB_KEY_Cyrillic_de, WLR_MODIFIER_LOGO | WLR_MODIFIER_CAPS, XKB_KEY_l),
        "non-Latin with Caps Lock matches via fallback");
    expect(mf("CTRL+ALT+2", XKB_KEY_ecaron, XKB_KEY_ecaron, WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT, XKB_KEY_2),
        "Czech number row matches via fallback");
    expect(mf("CTRL+Cyrillic_de", XKB_KEY_Cyrillic_de, XKB_KEY_Cyrillic_de, WLR_MODIFIER_CTRL, XKB_KEY_l),
        "explicit non-Latin binding still matches");
    expect(!mf("CTRL+z", XKB_KEY_y, XKB_KEY_y, WLR_MODIFIER_CTRL, XKB_KEY_z),
        "Latin layout letter ignores fallback");
    expect(!mf("CTRL+a", XKB_KEY_Return, XKB_KEY_Return, WLR_MODIFIER_CTRL, XKB_KEY_a),
        "special key ignores fallback");
}

} // namespace

int main() {
    expect(roundtrip("CTRL+ALT+Return") == "Ctrl+Alt+Return", "chord");
    expect(roundtrip("LOGO+SHIFT+CTRL+f") == "Ctrl+Shift+Meta+f", "modifier order is fixed");
    expect(roundtrip("F11") == "F11", "bare key");
    expect(roundtrip("LOGO") == "Meta (tap)", "bare-modifier tap");
    expect(roundtrip("NUM+KP_1") == "Num+KP_1", "num modifier");
    expect(!parse_trigger(QStringLiteral("BOGUS+a")), "unknown modifier rejected");
    expect(!parse_trigger(QString()), "empty rejected");

    expect(!parse_trigger(QStringLiteral("CTRL+")), "trailing + rejected");
    expect(!parse_trigger(QStringLiteral("CTRL++a")), "empty middle part rejected");
    expect(parse_trigger(QStringLiteral("CTRL+A"))->keysym == XKB_KEY_a, "keysym lowercased");

    const auto m = [](const char *t, xkb_keysym_t translated, xkb_keysym_t level0, uint32_t mods) {
        return trigger_matches(*parse_trigger(QString::fromLatin1(t)), translated, level0, mods);
    };
    expect(m("LOGO+l", XKB_KEY_L, XKB_KEY_l, WLR_MODIFIER_LOGO | WLR_MODIFIER_CAPS), "caps lock letter");
    expect(m("CTRL+SHIFT+a", XKB_KEY_A, XKB_KEY_a, WLR_MODIFIER_CTRL | WLR_MODIFIER_SHIFT), "ctrl+shift+letter");
    expect(m("SHIFT+exclam", XKB_KEY_exclam, XKB_KEY_1, WLR_MODIFIER_SHIFT), "translated sym");
    expect(m("SHIFT+1", XKB_KEY_exclam, XKB_KEY_1, WLR_MODIFIER_SHIFT), "level-0 sym");
    expect(m("SHIFT+Tab", XKB_KEY_ISO_Left_Tab, XKB_KEY_Tab, WLR_MODIFIER_SHIFT), "shift+tab");
    expect(!m("CTRL+a", XKB_KEY_a, XKB_KEY_a, WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT), "extra modifier");
    expect(!m("CTRL+a", XKB_KEY_b, XKB_KEY_b, WLR_MODIFIER_CTRL), "wrong key");
    expect(!m("LOGO", XKB_KEY_NoSymbol, XKB_KEY_NoSymbol, WLR_MODIFIER_LOGO), "tap never key-matches");

    const auto allowed = [](const char *t) { return trigger_allowed(*parse_trigger(QString::fromLatin1(t))); };
    expect(!allowed("a"), "bare letter refused");
    expect(!allowed("SHIFT+a"), "shift-only refused");
    expect(allowed("CTRL+a"), "ctrl letter ok");
    expect(allowed("F11"), "F-key ok");
    expect(allowed("XF86AudioMute"), "XF86 ok");
    expect(allowed("Print"), "Print ok");
    expect(allowed("LOGO"), "tap ok");

    test_modifier_tap();
    test_non_latin_fallback();

    return failures == 0 ? 0 : 1;
}
