// SPDX-License-Identifier: LGPL-3.0-or-later
//
// wlroots log sink that rate-limits GPU context-lost error bursts so a dead
// GLES2/EGL/Vulkan context cannot flood biome.log.

#pragma once

extern "C" {
#include <wlr/util/log.h>
}

#include <cstdint>
#include <string_view>

struct ContextLostLogLimiter {
    static constexpr uint64_t kBurstLimit = 5;
    static constexpr int64_t kWindowMs = 5000;

    int64_t window_start_ms = -1;
    uint64_t allowed_in_window = 0;
    uint64_t suppressed = 0;

    static bool is_context_lost_message(std::string_view msg);

    // Returns true if msg should be logged; sets *flushed_suppressed when an
    // expired suppression window had dropped messages.
    bool check(std::string_view msg, int64_t now_ms, uint64_t *flushed_suppressed);

    // Drains any pending suppressed count without resetting the active window.
    uint64_t flush();
};

void biome_log_init(wlr_log_importance verbosity);
void biome_log_flush_suppressed();
