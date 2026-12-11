// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Fuzz target for core/output_config.cpp and core/output_arrange.cpp:
// mode/INI parsing bounds and output-layout gap-closing invariants.

#include "tests/fuzz/fuzz.h"

#include "core/config.h"
#include "core/output_arrange.h"
#include "core/output_config.h"
#include "core/output_scale.h"

#include <QDir>
#include <QFile>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

struct FuzzEnv {
    std::string root;
    QString conf_path;

    FuzzEnv() {
        qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &) {});
        char tmpl[] = "/tmp/biome-fuzz-outcfg.XXXXXX";
        char *dir = mkdtemp(tmpl);
        BIOME_FUZZ_CHECK(dir != nullptr);
        root = dir;
        conf_path = QString::fromLocal8Bit(dir) + QStringLiteral("/Biome.conf");
    }

    ~FuzzEnv() {
        if (!root.empty()) {
            QDir(QString::fromLocal8Bit(root.c_str())).removeRecursively();
        }
    }
};

FuzzEnv &env() {
    static FuzzEnv instance;
    return instance;
}

void check_layout_invariants(std::vector<wlr_box> boxes, size_t anchor) {
    const std::vector<wlr_box> orig = boxes;
    const std::vector<int> comps = layout_components(boxes);
    BIOME_FUZZ_CHECK(comps.size() == boxes.size());
    for (int c : comps) {
        BIOME_FUZZ_CHECK(c >= 0 && static_cast<size_t>(c) < boxes.size());
    }

    const bool closed = close_layout_gaps(boxes, anchor);
    BIOME_FUZZ_CHECK(boxes.size() == orig.size());
    for (size_t i = 0; i < boxes.size(); i++) {
        BIOME_FUZZ_CHECK(boxes[i].width == orig[i].width);
        BIOME_FUZZ_CHECK(boxes[i].height == orig[i].height);
    }
    if (anchor < boxes.size()) {
        BIOME_FUZZ_CHECK(boxes[anchor].x == orig[anchor].x);
        BIOME_FUZZ_CHECK(boxes[anchor].y == orig[anchor].y);
    }
    if (closed && !boxes.empty() && anchor < boxes.size()) {
        const std::vector<int> after = layout_components(boxes);
        for (int c : after) {
            BIOME_FUZZ_CHECK(c == 0);
        }
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FuzzEnv &e = env();
    if (size == 0) {
        return 0;
    }

    const uint8_t mode = data[0] % 3;
    const uint8_t *payload = data + 1;
    const size_t payload_size = std::min<size_t>(size - 1, 16 * 1024);

    if (mode == 0) {
        // Direct parse_mode() fuzzing.
        const QString raw = QString::fromUtf8(
            reinterpret_cast<const char *>(payload), static_cast<qsizetype>(payload_size));
        const std::optional<OutputConfig::Mode> m = parse_mode(raw, QStringLiteral("FUZZ-1"));
        if (m.has_value()) {
            BIOME_FUZZ_CHECK(m->width > 0 && m->height > 0);
            BIOME_FUZZ_CHECK(m->refresh_mhz >= 0);
        }
    } else if (mode == 1) {
        // Full [Outputs] INI config parsing + effective layout checks.
        QFile f(e.conf_path);
        BIOME_FUZZ_CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        if (payload_size > 0) {
            f.write(reinterpret_cast<const char *>(payload), static_cast<qint64>(payload_size));
        }
        f.close();

        const auto configs = load_output_configs(load_biome_config_file(e.conf_path));
        std::vector<wlr_box> boxes;
        for (const auto &[name, cfg] : configs) {
            (void)name;
            if (cfg.scale.has_value()) {
                BIOME_FUZZ_CHECK(std::isfinite(*cfg.scale) && *cfg.scale > 0.0 && *cfg.scale <= 10.0);
            }
            BIOME_FUZZ_CHECK(cfg.transform >= WL_OUTPUT_TRANSFORM_NORMAL
                && cfg.transform <= WL_OUTPUT_TRANSFORM_FLIPPED_270);
            BIOME_FUZZ_CHECK(cfg.rgb_range == OutputConfig::RgbRange::Full
                || cfg.rgb_range == OutputConfig::RgbRange::Automatic
                || cfg.rgb_range == OutputConfig::RgbRange::Limited);
            if (cfg.mode.has_value()) {
                BIOME_FUZZ_CHECK(cfg.mode->width > 0 && cfg.mode->height > 0);
                BIOME_FUZZ_CHECK(cfg.mode->refresh_mhz >= 0);
            }
            if (cfg.enabled && boxes.size() < 8) {
                const int w = cfg.mode ? std::min(cfg.mode->width, 16384) : 1920;
                const int h = cfg.mode ? std::min(cfg.mode->height, 16384) : 1080;
                const int x = cfg.position ? std::clamp(cfg.position->first, -50000, 50000) : 0;
                const int y = cfg.position ? std::clamp(cfg.position->second, -50000, 50000) : 0;
                const wlr_box box = effective_layout_box(x, y, w, h, cfg.transform,
                    static_cast<float>(cfg.scale.value_or(1.0)));
                if (box.width > 0 && box.height > 0) {
                    boxes.push_back(box);
                }
            }
        }
        if (!boxes.empty()) {
            check_layout_invariants(boxes, 0);
        }
    } else {
        // Structured output_arrange geometry and relayout planning.
        const size_t count = std::min<size_t>(payload_size / 8, 8);
        std::vector<wlr_box> boxes;
        std::vector<RelayoutOutput> relayout;
        boxes.reserve(count);
        relayout.reserve(count);
        for (size_t i = 0; i < count; i++) {
            const uint8_t *p = payload + i * 8;
            const int x = (static_cast<int>(p[0]) - 128) * 64;
            const int y = (static_cast<int>(p[1]) - 128) * 64;
            const int w = 64 + static_cast<int>(p[2]) * 16;
            const int h = 64 + static_cast<int>(p[3]) * 16;
            const int transform = p[4] & 7;
            const float scale = (p[5] == 0) ? 0.0f : (0.5f + static_cast<float>(p[5] & 15) * 0.25f);
            const wlr_box box = effective_layout_box(x, y, w, h, transform, scale);
            BIOME_FUZZ_CHECK(box.width > 0 && box.height > 0);
            boxes.push_back(box);

            RelayoutOutput ro;
            ro.has_position = (p[6] & 1) != 0;
            ro.auto_configured = (p[6] & 2) != 0;
            ro.generation = p[6] >> 2;
            ro.x = x;
            ro.y = y;
            ro.cur_x = (static_cast<int>(p[7]) - 128) * 64;
            ro.cur_y = y;
            relayout.push_back(ro);
        }
        const size_t anchor = count > 0 ? (payload[0] % count) : 0;
        check_layout_invariants(boxes, anchor);

        const std::vector<RelayoutStep> steps = plan_relayout(relayout);
        BIOME_FUZZ_CHECK(steps.size() == relayout.size());

        // EDID-DPI default scale invariants across arbitrary dimensions.
        for (size_t i = 0; i + 8 <= payload_size && i < 64; i += 8) {
            const uint8_t *p = payload + i;
            const int pw = static_cast<int>(static_cast<uint16_t>(p[0] | (p[1] << 8))) - 1024;
            const int ph = static_cast<int>(static_cast<uint16_t>(p[2] | (p[3] << 8))) - 1024;
            const int mw = static_cast<int>(static_cast<uint16_t>(p[4] | (p[5] << 8))) - 128;
            const int mh = static_cast<int>(static_cast<uint16_t>(p[6] | (p[7] << 8))) - 128;
            const char *out_name = (p[0] & 1) ? "eDP-1" : "DP-1";
            const double s = default_output_scale(out_name, pw, ph, mw, mh);
            BIOME_FUZZ_CHECK(std::isfinite(s) && s >= 1.0 && s <= 3.0);
            BIOME_FUZZ_CHECK(std::fabs(s * 4.0 - std::round(s * 4.0)) < 1e-9);
        }
    }

    return 0;
}
