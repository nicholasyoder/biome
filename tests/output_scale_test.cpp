// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/output_scale.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

int failures = 0;

void expect_eq(double got, double want, const char *what) {
    if (std::fabs(got - want) > 1e-9) {
        std::fprintf(stderr, "FAIL: %s (got %.4f, want %.4f)\n", what, got, want);
        ++failures;
    }
}

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

} // namespace

int main() {
    // Connector classification.
    expect(is_internal_output("eDP-1"), "eDP-1 is internal");
    expect(is_internal_output("LVDS-1"), "LVDS-1 is internal");
    expect(is_internal_output("DSI-1"), "DSI-1 is internal");
    expect(!is_internal_output("DP-1"), "DP-1 is external");
    expect(!is_internal_output("HDMI-A-1"), "HDMI-A-1 is external");
    expect(!is_internal_output("HEADLESS-1"), "HEADLESS-1 is external");
    expect(!is_internal_output(""), "empty is external");

    // Missing / invalid dimensions stay at 1.0.
    expect_eq(default_output_scale("DP-1", 3840, 2160, 0, 0), 1.0, "zero phys size");
    expect_eq(default_output_scale("DP-1", 3840, 2160, -597, 336), 1.0, "negative phys size");
    expect_eq(default_output_scale("DP-1", 0, 2160, 597, 336), 1.0, "zero pixel size");
    expect_eq(default_output_scale(nullptr, 3840, 2160, 597, 336), 1.75, "null name treated as external");

    // Standard external monitors (96 DPI target, < 1.20 deadzone stays at 1.0).
    expect_eq(default_output_scale("DP-1", 1920, 1080, 531, 299), 1.0, "24in 1080p desktop");
    expect_eq(default_output_scale("DP-1", 1920, 1080, 598, 336), 1.0, "27in 1080p desktop");
    expect_eq(default_output_scale("DP-1", 2560, 1440, 597, 336), 1.0, "27in 1440p desktop stays 1.0");
    expect_eq(default_output_scale("DP-1", 3440, 1440, 797, 334), 1.0, "34in 3440x1440 ultrawide stays 1.0");
    expect_eq(default_output_scale("DP-1", 5120, 1440, 1193, 336), 1.0, "49in 5120x1440 superwide stays 1.0");
    expect_eq(default_output_scale("DP-1", 2560, 1440, 527, 296), 1.25, "24in 1440p desktop");
    expect_eq(default_output_scale("DP-1", 3840, 2160, 708, 398), 1.5, "32in 4K desktop");
    expect_eq(default_output_scale("DP-1", 3840, 2160, 597, 336), 1.75, "27in 4K desktop");
    expect_eq(default_output_scale("DP-1", 3840, 2160, 527, 296), 2.0, "24in 4K desktop");
    expect_eq(default_output_scale("DP-1", 5120, 2880, 597, 336), 2.25, "27in 5K desktop");
    expect_eq(default_output_scale("DP-1", 6016, 3384, 701, 394), 2.25, "32in 6K desktop");
    expect_eq(default_output_scale("DP-1", 5120, 2160, 929, 392), 1.5, "40in 5K2K ultrawide");

    // Internal laptop/handheld panels (125 DPI target).
    expect_eq(default_output_scale("eDP-1", 1920, 1080, 344, 194), 1.0, "15.6in 1080p laptop");
    expect_eq(default_output_scale("eDP-1", 1920, 1080, 309, 174), 1.25, "14in 1080p laptop");
    expect_eq(default_output_scale("eDP-1", 1920, 1200, 302, 189), 1.25, "14in 1920x1200 laptop");
    expect_eq(default_output_scale("eDP-1", 2256, 1504, 285, 190), 1.5, "13.5in Framework 13");
    expect_eq(default_output_scale("eDP-1", 2880, 1920, 285, 190), 2.0, "13.5in Framework 13 2.8K");
    expect_eq(default_output_scale("eDP-1", 2880, 1800, 302, 189), 2.0, "14in 2880x1800 OLED laptop");
    expect_eq(default_output_scale("eDP-1", 3024, 1964, 302, 196), 2.0, "14.2in 3024x1964 laptop");
    expect_eq(default_output_scale("eDP-1", 2560, 1600, 345, 215), 1.5, "16in 2560x1600 laptop");
    expect_eq(default_output_scale("eDP-1", 3840, 2400, 345, 215), 2.25, "16in 4K laptop");
    expect_eq(default_output_scale("eDP-1", 3840, 2400, 288, 180), 2.75, "13.4in 4K laptop");

    // Same panel geometry gets lower scale on internal (125 DPI) vs external (96 DPI).
    expect_eq(default_output_scale("DP-1", 3840, 2400, 288, 180), 3.0, "13.4in 4K external clamps to 3.0");
    expect_eq(default_output_scale("DP-1", 1920, 1080, 344, 194), 1.5, "15.6in 1080p external");
    expect_eq(default_output_scale("eDP-1", 1920, 1080, 344, 194), 1.0, "15.6in 1080p internal");

    // Logical short-axis floor keeps small screens >= 720 logical px.
    expect_eq(default_output_scale("DSI-1", 1280, 800, 151, 94), 1.0, "7in 1280x800 handheld stays 1.0");
    expect_eq(default_output_scale("DSI-1", 800, 1280, 151, 94), 1.0, "portrait native handheld with swapped EDID");
    expect_eq(default_output_scale("eDP-1", 1600, 2560, 190, 119), 2.0, "8.8in 2560x1600 portrait handheld capped at 2.0");

    // Lying TVs / projectors: aspect-ratio sentinels, diagonal bounds, aspect mismatch.
    expect_eq(default_output_scale("HDMI-A-1", 3840, 2160, 160, 90), 1.0, "lying TV 160x90 mm");
    expect_eq(default_output_scale("HDMI-A-1", 3840, 2160, 160, 100), 1.0, "lying TV 160x100 mm");
    expect_eq(default_output_scale("HDMI-A-1", 3840, 2160, 16, 9), 1.0, "lying TV 16x9 mm");
    expect_eq(default_output_scale("HDMI-A-1", 3840, 2160, 16, 10), 1.0, "lying TV 16x10 mm");
    expect_eq(default_output_scale("HDMI-A-1", 7680, 4320, 1600, 900), 1.0, "lying TV 1600x900 mm");
    expect_eq(default_output_scale("HDMI-A-1", 3840, 2160, 1218, 685), 1.0, "55in 4K TV");
    expect_eq(default_output_scale("HDMI-A-1", 7680, 4320, 1660, 934), 1.0, "75in 8K TV exceeds external max diag");
    expect_eq(default_output_scale("HDMI-A-1", 3840, 2160, 180, 101), 1.0, "8in external below external min diag");
    expect_eq(default_output_scale("eDP-1", 3840, 2160, 80, 45), 1.0, "3.6in internal below internal min diag");
    expect_eq(default_output_scale("eDP-1", 7680, 4320, 800, 450), 1.0, "36in internal exceeds internal max diag");
    expect_eq(default_output_scale("HDMI-A-1", 3840, 2160, 300, 300), 1.0, "square bogus EDID on 16:9");
    expect_eq(default_output_scale("HDMI-A-1", 3840, 2160, 400, 300), 1.0, "4:3 bogus EDID on 16:9");
    expect_eq(default_output_scale("HDMI-A-1", 1024, 768, 597, 336), 1.0, "4:3 mode on 16:9 panel");

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    std::puts("output_scale: all passed");
    return EXIT_SUCCESS;
}
