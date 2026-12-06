// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Fuzz target for core/trigger.cpp: shortcuts-spec parsing, bare-key policy,
// trigger matching, Latin fallback helpers, and bare-modifier tap tracking.

#include "tests/fuzz/fuzz.h"

#include "core/trigger.h"

#include <QString>

#include <algorithm>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    constexpr size_t kMaxLen = 4096;
    const size_t n = std::min(size, kMaxLen);
    const QString raw = QString::fromUtf8(reinterpret_cast<const char *>(data), static_cast<qsizetype>(n));

    const std::optional<ParsedTrigger> parsed = parse_trigger(raw);
    const bool has_empty_part = raw.isEmpty() || raw.startsWith('+') || raw.endsWith('+')
        || raw.contains(QLatin1String("++"));
    if (has_empty_part) {
        BIOME_FUZZ_CHECK(!parsed.has_value());
    }

    if (parsed.has_value()) {
        const ParsedTrigger &t = *parsed;
        constexpr uint32_t kAllKnownMods = kMatchableModifierMask | WLR_MODIFIER_MOD2;
        BIOME_FUZZ_CHECK((t.modmask & ~kAllKnownMods) == 0);

        const bool allowed = trigger_allowed(t);
        const QString desc = describe_trigger(t);

        if (t.keysym == XKB_KEY_NoSymbol) {
            BIOME_FUZZ_CHECK(t.modmask != 0 && (t.modmask & (t.modmask - 1)) == 0);
            BIOME_FUZZ_CHECK(allowed);
            BIOME_FUZZ_CHECK(desc.endsWith(QLatin1String(" (tap)")));
            BIOME_FUZZ_CHECK(!trigger_matches(t, XKB_KEY_a, XKB_KEY_a, t.modmask));
        } else {
            BIOME_FUZZ_CHECK(t.keysym == xkb_keysym_to_lower(t.keysym));
            if (t.modmask & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO)) {
                BIOME_FUZZ_CHECK(allowed);
            }
            if ((t.modmask & ~kMatchableModifierMask) == 0) {
                BIOME_FUZZ_CHECK(trigger_matches(t, t.keysym, t.keysym, t.modmask));
                BIOME_FUZZ_CHECK(trigger_matches(t, t.keysym, t.keysym,
                    t.modmask | WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2));
            }
        }

        // Exercise matching with fuzz-derived keysyms and modifier masks.
        if (n >= 4) {
            const xkb_keysym_t translated = static_cast<xkb_keysym_t>(data[0])
                | (static_cast<xkb_keysym_t>(data[1]) << 8);
            const xkb_keysym_t level0 = static_cast<xkb_keysym_t>(data[2]);
            const uint32_t mods = static_cast<uint32_t>(data[3]);
            const xkb_keysym_t fallback = latin_fallback_keysym(nullptr, 0, data[0], translated, level0);
            const bool m1 = trigger_matches(t, translated, level0, mods, fallback);
            const bool m2 = trigger_matches(t, translated, level0,
                mods | WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2, fallback);
            BIOME_FUZZ_CHECK(m1 == m2);
        }
    }

    // Exercise evdev_fallback_keysym and ModifierTap state transitions.
    ModifierTap tap;
    static const xkb_keysym_t kSampleSyms[] = {
        XKB_KEY_Shift_L, XKB_KEY_Control_L, XKB_KEY_Alt_L, XKB_KEY_Super_L,
        XKB_KEY_a, XKB_KEY_Tab, XKB_KEY_Escape, XKB_KEY_NoSymbol,
    };
    const size_t steps = std::min<size_t>(n / 2, 32);
    for (size_t i = 0; i < steps; i++) {
        const uint8_t b0 = data[i * 2];
        const uint8_t b1 = data[i * 2 + 1];
        (void)evdev_fallback_keysym(b0);
        const xkb_keysym_t sym = kSampleSyms[b0 & 7];
        const uint32_t mods = b1 & 0x7f;
        const bool pressed = (b0 & 8) != 0;
        const bool consumed = (b0 & 16) != 0;
        const ModifierTap::Result res = tap.step(sym, mods, pressed, consumed);
        BIOME_FUZZ_CHECK((res.fire & ~kMatchableModifierMask) == 0);
        BIOME_FUZZ_CHECK(res.fire == 0 || (res.fire & (res.fire - 1)) == 0);
        BIOME_FUZZ_CHECK(!(res.fire != 0 && res.swallow));
    }

    return 0;
}
