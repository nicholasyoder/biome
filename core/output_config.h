// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Bridge between Biome's config (core/config.h) and core/output.cpp.
// Group "Outputs" with a subgroup per wlr connector name (e.g. "eDP-1").
// On disk that's a single [Outputs] section with backslash-escaped keys,
// e.g. "eDP-1\enabled=true" - QSettings' canonical INI form for nested
// groups, not a separate [Outputs/eDP-1] header per connector.

#pragma once

#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <wayland-server-protocol.h> // enum wl_output_transform

struct OutputConfig {
    bool enabled = true;

    struct Mode {
        int width = 0;
        int height = 0;
        int refresh_mhz = 0; // 0 = unspecified (match on resolution only)
    };
    std::optional<Mode> mode; // nullopt = "preferred"

    std::optional<double> scale; // nullopt = automatic EDID-DPI default
    std::optional<std::pair<int, int>> position; // nullopt = auto-arrange
    // server->output_mgmt.layout_generation when `position` was recorded (Biome.conf = 0).
    unsigned position_generation = 0;
    wl_output_transform transform = WL_OUTPUT_TRANSFORM_NORMAL;

    // DRM "Broadcast RGB". Full by default: with kernel >= 7.3 amdgpu's Automatic
    // sends limited range to HDMI-capable sinks at CTA timings, and some monitors
    // then show washed out.
    enum class RgbRange { Full, Automatic, Limited };
    RgbRange rgb_range = RgbRange::Full;

    // Explicit wlr-output-management-v1 / config VRR preference (false = auto for fullscreen).
    bool adaptive_sync = false;

    // BT.2020 + PQ output, on displays that support it. Off by default.
    bool hdr = false;
};

// "WIDTHxHEIGHT[@HZ]"; nullopt for "preferred" or malformed input (logged).
class BiomeConfig;
class QString;
std::optional<OutputConfig::Mode> parse_mode(const QString &raw, const QString &connector);

// Per-connector overrides keyed by wlr connector name. Malformed fields log
// a warning and keep OutputConfig{}'s defaults. Startup-only.
std::unordered_map<std::string, OutputConfig> load_output_configs(const BiomeConfig &settings);
std::unordered_map<std::string, OutputConfig> load_output_configs();

// Writes these connectors' entries to the user Biome.conf (never conf.d), in
// the format load_output_configs() reads back exactly. Unset mode/position
// leave the existing keys alone.
void save_output_configs(const std::vector<std::pair<std::string, OutputConfig>> &configs);
