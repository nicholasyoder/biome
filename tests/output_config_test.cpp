// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/config.h"
#include "core/output_config.h"

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <cmath>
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

OutputConfig config(OutputConfig::Mode mode, float scale, wl_output_transform transform, int x, int y) {
    OutputConfig cfg;
    cfg.mode = mode;
    cfg.scale = scale;
    cfg.transform = transform;
    cfg.position = std::make_pair(x, y);
    return cfg;
}

bool same(const OutputConfig &a, const OutputConfig &b) {
    bool mode_same = a.mode.has_value() == b.mode.has_value() &&
        (!a.mode || (a.mode->width == b.mode->width && a.mode->height == b.mode->height &&
                     a.mode->refresh_mhz == b.mode->refresh_mhz));
    bool scale_same = a.scale.has_value() == b.scale.has_value() &&
        (!a.scale || static_cast<float>(*a.scale) == static_cast<float>(*b.scale));
    return a.enabled == b.enabled && mode_same && scale_same &&
        a.position == b.position && a.transform == b.transform && a.rgb_range == b.rgb_range && a.hdr == b.hdr &&
        a.adaptive_sync == b.adaptive_sync;
}

} // namespace

int main() {
    // load_output_configs() reads the user file once, so save everything first.
    QTemporaryDir home;
    setenv("XDG_CONFIG_HOME", home.path().toLocal8Bit().constData(), 1);

    OutputConfig vrr_enabled = config({3840, 2160, 59997}, 1.5f, WL_OUTPUT_TRANSFORM_90, 0, 0);
    vrr_enabled.adaptive_sync = true;
    OutputConfig disabled = config({1920, 1080, 60000}, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL, 0, 0);
    disabled.enabled = false;
    disabled.rgb_range = OutputConfig::RgbRange::Limited;
    disabled.hdr = true;
    OutputConfig never_placed; // no mode/position: those keys stay unwritten
    never_placed.enabled = false;
    const std::vector<std::pair<std::string, OutputConfig>> saved = {
        {"DP-1", vrr_enabled},
        {"DP-2", config({2560, 1440, 144000}, 1.00390625f, WL_OUTPUT_TRANSFORM_FLIPPED_270, 1440, -200)},
        {"HDMI-A-1", config({1280, 720, 0}, 4.0f / 3.0f, WL_OUTPUT_TRANSFORM_180, 3990, 0)},
        {"WL-1", disabled},
        {"WL-2", never_placed},
    };
    save_output_configs(saved);

    const auto loaded = load_output_configs();
    expect(loaded.size() == saved.size(), "every saved connector loads");
    for (const auto &[connector, cfg] : saved) {
        auto it = loaded.find(connector);
        expect(it != loaded.end() && same(it->second, cfg), connector.c_str());
    }

    const auto mode = [](const char *raw) { return parse_mode(QString::fromLatin1(raw), QStringLiteral("T")); };
    auto m = mode("1920x1080@59.94");
    expect(m && m->width == 1920 && m->height == 1080 && m->refresh_mhz == 59940, "mode: fractional refresh");
    m = mode(" 2560X1440 ");
    expect(m && m->width == 2560 && m->refresh_mhz == 0, "mode: no refresh, upper X, whitespace");
    m = mode("1280x720@bogus");
    expect(m && m->width == 1280 && m->refresh_mhz == 0, "mode: bad refresh ignored");
    m = mode("1280x720@inf");
    expect(m && m->width == 1280 && m->refresh_mhz == 0, "mode: inf refresh ignored");
    m = mode("1280x720@1e300");
    expect(m && m->width == 1280 && m->refresh_mhz == 0, "mode: huge refresh ignored");
    expect(!mode("preferred") && !mode("Preferred") && !mode(""), "mode: preferred");
    expect(!mode("garbage") && !mode("x1080") && !mode("1920x") && !mode("-1x5"), "mode: malformed");

    // Non-finite scale values must fall back to 1.0; omitted or "auto" stay unset (auto EDID-DPI).
    const QString bad_ini = home.filePath(QStringLiteral("bad.conf"));
    QFile f(bad_ini);
    expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "open bad.conf");
    f.write("[Outputs]\nDP-9\\scale=nan\nDP-10\\scale=inf\nDP-11\\adaptive_sync=true\nDP-12\\adaptive_sync=bogus\nDP-13\\scale=auto\n");
    f.close();
    const auto bad = load_output_configs(load_biome_config_file(bad_ini));
    expect(bad.count("DP-9") == 1 && bad.at("DP-9").scale == 1.0 && !bad.at("DP-9").adaptive_sync,
           "nan scale falls back to 1.0 and default adaptive_sync is false");
    expect(bad.count("DP-10") == 1 && bad.at("DP-10").scale == 1.0, "inf scale falls back to 1.0");
    expect(bad.count("DP-11") == 1 && bad.at("DP-11").adaptive_sync && !bad.at("DP-11").scale.has_value(),
           "adaptive_sync=true parses true and leaves scale unset");
    expect(bad.count("DP-12") == 1 && !bad.at("DP-12").adaptive_sync, "malformed adaptive_sync falls back to false");
    expect(bad.count("DP-13") == 1 && !bad.at("DP-13").scale.has_value(), "scale=auto leaves scale unset");

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("output_config: all passed");
    return EXIT_SUCCESS;
}
