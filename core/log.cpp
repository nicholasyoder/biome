// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/log.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <unistd.h>

namespace {

std::mutex g_log_mutex;
ContextLostLogLimiter g_limiter;
timespec g_start_time = {-1, 0};

constexpr const char *kColors[] = {
    "",          // WLR_SILENT
    "\x1B[1;31m", // WLR_ERROR
    "\x1B[1;34m", // WLR_INFO
    "\x1B[1;90m", // WLR_DEBUG
};

constexpr const char *kHeaders[] = {
    "",
    "[ERROR]",
    "[INFO]",
    "[DEBUG]",
};

int64_t monotonic_ms(const timespec &ts) {
    return static_cast<int64_t>(ts.tv_sec) * 1000 + static_cast<int64_t>(ts.tv_nsec) / 1000000;
}

void init_start_time_locked() {
    if (g_start_time.tv_sec < 0) {
        clock_gettime(CLOCK_MONOTONIC, &g_start_time);
    }
}

void write_line_locked(wlr_log_importance verbosity, const timespec &now, std::string_view msg) {
    int64_t sec = now.tv_sec - g_start_time.tv_sec;
    int64_t nsec = now.tv_nsec - g_start_time.tv_nsec;
    if (nsec < 0) {
        sec -= 1;
        nsec += 1000000000;
    }
    if (sec < 0) {
        sec = 0;
        nsec = 0;
    }

    const unsigned idx = verbosity < WLR_LOG_IMPORTANCE_LAST
        ? static_cast<unsigned>(verbosity)
        : static_cast<unsigned>(WLR_LOG_IMPORTANCE_LAST - 1);
    const bool tty = isatty(STDERR_FILENO) != 0;

    fprintf(stderr, "%02d:%02d:%02d.%03ld ",
            static_cast<int>(sec / 3600),
            static_cast<int>((sec / 60) % 60),
            static_cast<int>(sec % 60),
            static_cast<long>(nsec / 1000000));
    if (tty) {
        fprintf(stderr, "%s%.*s\x1B[0m\n", kColors[idx], static_cast<int>(msg.size()), msg.data());
    } else {
        fprintf(stderr, "%s %.*s\n", kHeaders[idx], static_cast<int>(msg.size()), msg.data());
    }
}

void write_suppressed_locked(const timespec &now, uint64_t count) {
    if (count == 0) {
        return;
    }
    char summary[128];
    int n = snprintf(summary, sizeof(summary),
                     "[biome/log] suppressed %llu GPU context-lost log messages",
                     static_cast<unsigned long long>(count));
    if (n > 0) {
        write_line_locked(WLR_ERROR, now, std::string_view(summary, static_cast<size_t>(n)));
    }
}

void biome_log_callback(wlr_log_importance verbosity, const char *fmt, va_list args) {
    if (verbosity > wlr_log_get_verbosity()) {
        return;
    }

    char buf[2048];
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    if (n < 0) {
        return;
    }
    const size_t len = static_cast<size_t>(n) < sizeof(buf) ? static_cast<size_t>(n) : sizeof(buf) - 1;
    const std::string_view msg(buf, len);

    timespec now = {};
    clock_gettime(CLOCK_MONOTONIC, &now);

    std::lock_guard<std::mutex> lock(g_log_mutex);
    init_start_time_locked();

    uint64_t flushed = 0;
    const bool allow = g_limiter.check(msg, monotonic_ms(now), &flushed);
    write_suppressed_locked(now, flushed);
    if (allow) {
        write_line_locked(verbosity, now, msg);
    }
}

} // namespace

bool ContextLostLogLimiter::is_context_lost_message(std::string_view msg) {
    return msg.find("GL_CONTEXT_LOST") != std::string_view::npos ||
           msg.find("EGL_CONTEXT_LOST") != std::string_view::npos ||
           msg.find("VK_ERROR_DEVICE_LOST") != std::string_view::npos ||
           msg.find("GPU reset (") != std::string_view::npos;
}

bool ContextLostLogLimiter::check(std::string_view msg, int64_t now_ms, uint64_t *flushed_suppressed) {
    if (flushed_suppressed != nullptr) {
        *flushed_suppressed = 0;
    }
    if (window_start_ms >= 0 && (now_ms - window_start_ms) >= kWindowMs) {
        if (flushed_suppressed != nullptr) {
            *flushed_suppressed = suppressed;
        }
        suppressed = 0;
        window_start_ms = -1;
        allowed_in_window = 0;
    }

    if (!is_context_lost_message(msg)) {
        return true;
    }

    if (window_start_ms < 0) {
        window_start_ms = now_ms;
        allowed_in_window = 0;
    }
    if (allowed_in_window < kBurstLimit) {
        allowed_in_window++;
        return true;
    }
    suppressed++;
    return false;
}

uint64_t ContextLostLogLimiter::flush() {
    const uint64_t count = suppressed;
    suppressed = 0;
    return count;
}

void biome_log_init(wlr_log_importance verbosity) {
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        init_start_time_locked();
    }
    wlr_log_init(verbosity, biome_log_callback);
}

void biome_log_flush_suppressed() {
    timespec now = {};
    clock_gettime(CLOCK_MONOTONIC, &now);

    std::lock_guard<std::mutex> lock(g_log_mutex);
    init_start_time_locked();
    write_suppressed_locked(now, g_limiter.flush());
}
