// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/log.h"

#include <cstdio>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void test_detection() {
    expect(ContextLostLogLimiter::is_context_lost_message("[GLES2] GL_CONTEXT_LOST in glViewport()"),
           "matches GL_CONTEXT_LOST");
    expect(ContextLostLogLimiter::is_context_lost_message(
               "[EGL] command: eglMakeCurrent, error: EGL_CONTEXT_LOST (0x300e)"),
           "matches EGL_CONTEXT_LOST");
    expect(ContextLostLogLimiter::is_context_lost_message("vkQueueSubmit failed: VK_ERROR_DEVICE_LOST"),
           "matches VK_ERROR_DEVICE_LOST");
    expect(ContextLostLogLimiter::is_context_lost_message("[render/gles2/pass.c:315] GPU reset (guilty)"),
           "matches GPU reset (");
    expect(!ContextLostLogLimiter::is_context_lost_message("Running Biome on WAYLAND_DISPLAY=wayland-0"),
           "ignores normal info line");
    expect(!ContextLostLogLimiter::is_context_lost_message("Re-creating renderer after GPU reset"),
           "ignores recovery status line");
}

void test_burst_and_window() {
    ContextLostLogLimiter limiter;
    uint64_t flushed = 99;

    // Normal messages always pass without starting a window.
    expect(limiter.check("normal line", 0, &flushed) && flushed == 0, "normal message at t=0 passes");

    // Distinct GL call names share one burst budget.
    const char *calls[] = {
        "[GLES2] GL_CONTEXT_LOST in glBindFramebuffer()",
        "[GLES2] GL_CONTEXT_LOST in glViewport()",
        "[GLES2] GL_CONTEXT_LOST in glBlendFunc()",
        "[GLES2] GL_CONTEXT_LOST in glDisable()",
        "[GLES2] GL_CONTEXT_LOST in glDrawArrays()",
    };
    for (uint64_t i = 0; i < ContextLostLogLimiter::kBurstLimit; ++i) {
        expect(limiter.check(calls[i], 0, &flushed) && flushed == 0, "within burst limit passes");
    }

    // Further messages within the window are suppressed.
    for (int i = 0; i < 20; ++i) {
        expect(!limiter.check("[GLES2] GL_CONTEXT_LOST in glUseProgram()", 1000 + i, &flushed) && flushed == 0,
               "over burst limit suppressed");
    }

    // Normal messages pass mid-window without resetting the suppression window.
    expect(limiter.check("unrelated error", 2000, &flushed) && flushed == 0, "normal message passes mid-window");
    expect(!limiter.check("[EGL] error: EGL_CONTEXT_LOST", 2001, &flushed) && flushed == 0,
           "normal message did not reset suppression window");

    // Explicit flush drains suppressed count without resetting the active window.
    expect(limiter.flush() == 21, "flush returns exact suppressed count");
    expect(limiter.flush() == 0, "second flush is zero");
    expect(!limiter.check("GPU reset (innocent)", 3000, &flushed) && flushed == 0,
           "flush did not reset active window");
    expect(!limiter.check("GPU reset (innocent)", 4999, &flushed) && flushed == 0,
           "still suppressed at window boundary - 1ms");

    // Window expires at kWindowMs: flushes pending count and grants a fresh burst.
    expect(limiter.check("[GLES2] GL_CONTEXT_LOST in glFlush()", 5000, &flushed) && flushed == 2,
           "window expiry flushes count and allows new message");
    for (uint64_t i = 1; i < ContextLostLogLimiter::kBurstLimit; ++i) {
        expect(limiter.check("[GLES2] GL_CONTEXT_LOST in glFlush()", 5001, &flushed) && flushed == 0,
               "fresh burst passes after window expiry");
    }
    expect(!limiter.check("[GLES2] GL_CONTEXT_LOST in glFlush()", 5002, &flushed) && flushed == 0,
           "suppressed again after second burst");

    // Normal message after window expiry flushes count and clears the window.
    expect(limiter.check("normal after expiry", 10000, &flushed) && flushed == 1,
           "normal message after expiry flushes suppressed count");
    expect(limiter.window_start_ms == -1 && limiter.suppressed == 0, "window cleared after expiry");
}

} // namespace

int main() {
    test_detection();
    test_burst_and_window();
    return failures == 0 ? 0 : 1;
}
