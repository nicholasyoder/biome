// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Bridge between Biome's config (core/config.h) and core/input.cpp.
// Group [Touchpad] in /etc/biome/conf.d/*.conf and ~/.config/Biome/Biome.conf;
// reloaded live when Biome.conf changes.

#pragma once

class BiomeConfig;

struct TouchpadConfig {
    enum class TapButtonMap { Lrm, Lmr };
    enum class DragLock { Disabled, Timeout, Sticky };
    enum class ClickMethod { Clickfinger, ButtonAreas, None };
    enum class ScrollMethod { TwoFinger, Edge, None };
    enum class AccelProfile { Adaptive, Flat };
    enum class SendEvents { Enabled, Disabled, DisabledOnExternalMouse };

    bool tap = true;
    TapButtonMap tap_button_map = TapButtonMap::Lrm;
    bool tap_and_drag = true;
    DragLock tap_drag_lock = DragLock::Disabled;
    ClickMethod click_method = ClickMethod::Clickfinger;
    ScrollMethod scroll_method = ScrollMethod::TwoFinger;
    bool natural_scroll = true;
    bool disable_while_typing = true;
    bool middle_emulation = false;
    bool left_handed = false;
    double accel_speed = 0.0;
    AccelProfile accel_profile = AccelProfile::Adaptive;
    SendEvents send_events = SendEvents::Enabled;

    bool operator==(const TouchpadConfig &other) const;
    bool operator!=(const TouchpadConfig &other) const { return !(*this == other); }
};

// Parses [Touchpad] from `config`. Invalid values log a warning and keep defaults.
TouchpadConfig parse_touchpad_config(const BiomeConfig &config);
// Startup snapshot via biome_config().
TouchpadConfig load_touchpad_config();
