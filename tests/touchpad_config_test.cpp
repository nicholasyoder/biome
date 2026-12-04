// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/touchpad_config.h"

#include "core/config.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>
#include <cstdlib>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void write_conf(const QString &dir, const char *contents) {
    QDir(dir).mkpath(QStringLiteral("Biome"));
    QFile f(dir + QStringLiteral("/Biome/Biome.conf"));
    expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "open Biome.conf");
    f.write(contents);
}

} // namespace

int main() {
    QTemporaryDir home;
    setenv("XDG_CONFIG_HOME", home.path().toLocal8Bit().constData(), 1);

    // Absent config: defaults (tap, 2-finger click/scroll, tap-and-drag, DWT enabled).
    {
        const TouchpadConfig cfg = parse_touchpad_config(load_biome_config());
        expect(cfg == TouchpadConfig{}, "absent config gives defaults");
        expect(cfg.tap, "default tap on");
        expect(cfg.tap_button_map == TouchpadConfig::TapButtonMap::Lrm, "default tap_button_map lrm");
        expect(cfg.tap_and_drag, "default tap_and_drag on");
        expect(cfg.tap_drag_lock == TouchpadConfig::DragLock::Disabled, "default tap_drag_lock off");
        expect(cfg.click_method == TouchpadConfig::ClickMethod::Clickfinger, "default clickfinger");
        expect(cfg.scroll_method == TouchpadConfig::ScrollMethod::TwoFinger, "default two_finger scroll");
        expect(cfg.natural_scroll, "default natural_scroll on");
        expect(cfg.disable_while_typing, "default dwt on");
        expect(!cfg.middle_emulation, "default middle_emulation off");
        expect(!cfg.left_handed, "default left_handed off");
        expect(cfg.accel_speed == 0.0, "default accel_speed 0");
        expect(cfg.accel_profile == TouchpadConfig::AccelProfile::Adaptive, "default adaptive accel");
        expect(cfg.send_events == TouchpadConfig::SendEvents::Enabled, "default send_events enabled");
    }

    // Explicit non-default values (with hyphen/case normalization).
    write_conf(home.path(),
        "[Touchpad]\n"
        "tap=false\n"
        "tap_button_map=LMR\n"
        "tap_and_drag=no\n"
        "tap_drag_lock=sticky\n"
        "click_method=button-areas\n"
        "scroll_method=edge\n"
        "natural_scroll=false\n"
        "disable_while_typing=0\n"
        "middle_emulation=on\n"
        "left_handed=yes\n"
        "accel_speed=0.45\n"
        "accel_profile=flat\n"
        "send_events=disabled-on-external-mouse\n");
    {
        const TouchpadConfig cfg = parse_touchpad_config(load_biome_config());
        expect(!cfg.tap, "tap=false");
        expect(cfg.tap_button_map == TouchpadConfig::TapButtonMap::Lmr, "tap_button_map=LMR");
        expect(!cfg.tap_and_drag, "tap_and_drag=no");
        expect(cfg.tap_drag_lock == TouchpadConfig::DragLock::Sticky, "tap_drag_lock=sticky");
        expect(cfg.click_method == TouchpadConfig::ClickMethod::ButtonAreas, "click_method=button-areas");
        expect(cfg.scroll_method == TouchpadConfig::ScrollMethod::Edge, "scroll_method=edge");
        expect(!cfg.natural_scroll, "natural_scroll=false");
        expect(!cfg.disable_while_typing, "disable_while_typing=0");
        expect(cfg.middle_emulation, "middle_emulation=on");
        expect(cfg.left_handed, "left_handed=yes");
        expect(cfg.accel_speed == 0.45, "accel_speed=0.45");
        expect(cfg.accel_profile == TouchpadConfig::AccelProfile::Flat, "accel_profile=flat");
        expect(cfg.send_events == TouchpadConfig::SendEvents::DisabledOnExternalMouse,
            "send_events=disabled-on-external-mouse");
    }

    // Alternate aliases (true for drag lock, 2fg, none, disabled).
    write_conf(home.path(),
        "[Touchpad]\n"
        "tap_drag_lock=true\n"
        "click_method=none\n"
        "scroll_method=2fg\n"
        "accel_speed=-1.0\n"
        "send_events=disabled\n");
    {
        const TouchpadConfig cfg = parse_touchpad_config(load_biome_config());
        expect(cfg.tap_drag_lock == TouchpadConfig::DragLock::Timeout, "tap_drag_lock=true -> timeout");
        expect(cfg.click_method == TouchpadConfig::ClickMethod::None, "click_method=none");
        expect(cfg.scroll_method == TouchpadConfig::ScrollMethod::TwoFinger, "scroll_method=2fg");
        expect(cfg.accel_speed == -1.0, "accel_speed=-1.0");
        expect(cfg.send_events == TouchpadConfig::SendEvents::Disabled, "send_events=disabled");
    }

    // Invalid values fall back to defaults rather than corrupting state.
    write_conf(home.path(),
        "[Touchpad]\n"
        "tap=bogus\n"
        "tap_button_map=xyz\n"
        "tap_drag_lock=forever\n"
        "click_method=telepathy\n"
        "scroll_method=wheel\n"
        "natural_scroll=maybe\n"
        "accel_speed=5.0\n"
        "accel_profile=turbo\n"
        "send_events=sometimes\n");
    {
        const TouchpadConfig cfg = parse_touchpad_config(load_biome_config());
        expect(cfg == TouchpadConfig{}, "invalid values fall back to defaults");
    }

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("touchpad_config: all passed");
    return EXIT_SUCCESS;
}
