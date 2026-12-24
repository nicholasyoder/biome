// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/output_scale.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double kMmPerInch = 25.4;
constexpr double kExternalTargetDpi = 96.0;
constexpr double kInternalTargetDpi = 125.0; // laptops are viewed closer, so smaller UI is fine
constexpr double kScaleDeadzone = 1.20;      // keep ~109 DPI 27" 1440p monitors at 1.0
constexpr double kMinScale = 1.0;
constexpr double kMaxScale = 3.0;
constexpr double kMinLogicalShortAxis = 720.0;
constexpr double kMaxAspectRatioMismatch = 1.15;

// Many TVs and AVRs encode their aspect ratio (16:9 / 16:10) as cm or mm size.
bool is_aspect_ratio_sentinel(int phys_w, int phys_h) {
    const int big = std::max(phys_w, phys_h);
    const int small = std::min(phys_w, phys_h);
    return (big == 16 && (small == 9 || small == 10)) ||
        (big == 160 && (small == 90 || small == 100)) ||
        (big == 1600 && (small == 900 || small == 1000));
}

} // namespace

bool is_internal_output(std::string_view name) {
    return name.rfind("eDP", 0) == 0 || name.rfind("LVDS", 0) == 0 || name.rfind("DSI", 0) == 0;
}

double default_output_scale(const char *name, int pixel_width, int pixel_height,
                            int phys_width_mm, int phys_height_mm) {
    if (pixel_width <= 0 || pixel_height <= 0 || phys_width_mm <= 0 || phys_height_mm <= 0) {
        return kMinScale;
    }
    if (is_aspect_ratio_sentinel(phys_width_mm, phys_height_mm)) {
        return kMinScale;
    }

    const bool internal = name != nullptr && is_internal_output(name);
    const double diag_in = std::hypot(static_cast<double>(phys_width_mm),
                                      static_cast<double>(phys_height_mm)) / kMmPerInch;
    const double min_diag_in = internal ? 5.0 : 10.0;
    const double max_diag_in = internal ? 30.0 : 65.0;
    if (!std::isfinite(diag_in) || diag_in < min_diag_in || diag_in > max_diag_in) {
        return kMinScale;
    }

    // Orientation-independent aspect check tolerates portrait-native panels with swapped EDID.
    const double px_ar = static_cast<double>(std::max(pixel_width, pixel_height)) /
        static_cast<double>(std::min(pixel_width, pixel_height));
    const double phys_ar = static_cast<double>(std::max(phys_width_mm, phys_height_mm)) /
        static_cast<double>(std::min(phys_width_mm, phys_height_mm));
    if (std::max(px_ar / phys_ar, phys_ar / px_ar) > kMaxAspectRatioMismatch) {
        return kMinScale;
    }

    const double dpi = std::hypot(static_cast<double>(pixel_width),
                                  static_cast<double>(pixel_height)) / diag_in;
    const double target_dpi = internal ? kInternalTargetDpi : kExternalTargetDpi;
    const double raw = dpi / target_dpi;
    if (!std::isfinite(raw) || raw < kScaleDeadzone) {
        return kMinScale;
    }

    const double stepped = std::round(raw * 4.0) / 4.0;
    const double max_logical_step =
        std::floor((static_cast<double>(std::min(pixel_width, pixel_height)) / kMinLogicalShortAxis) * 4.0) / 4.0;
    const double upper = std::clamp(max_logical_step, kMinScale, kMaxScale);
    return std::clamp(stepped, kMinScale, upper);
}
