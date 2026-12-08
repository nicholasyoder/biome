// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/frame_clock.h"

#include <cstdio>

namespace {

constexpr int64_t kUs = 1'000LL;
constexpr int64_t kMs = 1'000'000LL;
constexpr int64_t kSec = 1'000'000'000LL;

int failures = 0;

void expect(bool condition, const char *what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void test_conversions() {
    expect(refresh_ns_from_mhz(60000) == 16'666'666LL, "60 Hz mHz to ns");
    expect(refresh_ns_from_mhz(144000) == 6'944'444LL, "144 Hz mHz to ns");
    expect(refresh_ns_from_mhz(0) == 0, "0 mHz returns 0");
    expect(refresh_ns_from_mhz(-60000) == 0, "negative mHz returns 0");
    expect(refresh_ns_from_mhz(5000) == 0, "below 10 Hz rejected");
    expect(refresh_ns_from_mhz(2000000) == 0, "above 1000 Hz rejected");

    const timespec ts = ns_to_timespec(12 * kSec + 345'678'901LL);
    expect(ts.tv_sec == 12 && ts.tv_nsec == 345'678'901L, "ns_to_timespec splits sec/nsec");
    expect(timespec_to_ns(ts) == 12 * kSec + 345'678'901LL, "timespec_to_ns round-trips");
    const timespec neg = ns_to_timespec(-100);
    expect(neg.tv_sec == 0 && neg.tv_nsec == 0, "negative ns clamps to zero");
}

void test_unanchored_and_anchored_grid() {
    const int64_t R = refresh_ns_from_mhz(60000); // ~16.67 ms
    FrameClock clock;
    frame_clock_init(&clock, R);

    // Before first present, commits immediately to anchor the grid.
    const int64_t t0 = 10 * kSec;
    FramePlan p0 = frame_clock_plan(&clock, t0, /*bypass=*/false);
    expect(!p0.should_delay, "unanchored clock does not delay");
    expect(p0.predicted_present_ns == t0 + R, "unanchored predicts now + R");

    // Anchor grid at t0 + R.
    frame_clock_on_commit(&clock, 1, t0, t0 + 500 * kUs, p0.commit_deadline_ns,
                          p0.predicted_present_ns, false, false);
    frame_clock_on_present(&clock, 1, true, t0 + R, R, 1 * kMs, false);

    // Right after present (t0 + R + 100 us): should late-latch to t0 + 2R - (cost + margin).
    const int64_t t1 = t0 + R + 100 * kUs;
    FramePlan p1 = frame_clock_plan(&clock, t1, false);
    expect(p1.should_delay, "anchored clock delays right after vblank");
    expect(p1.commit_deadline_ns == t0 + 2 * R, "commit deadline aligns to next vblank");
    expect(p1.predicted_present_ns == t0 + 2 * R, "predicted present matches commit deadline");
    expect(p1.wake_time_ns == (t0 + 2 * R) - (1 * kMs + clock.safety_margin_ns),
           "wake time subtracts worst cost and safety margin");

    // After 500 ms idle: still aligns to hardware vblank phase.
    const int64_t t_idle = t0 + R + 30 * R + 2 * kMs;
    FramePlan p_idle = frame_clock_plan(&clock, t_idle, false);
    expect(p_idle.should_delay, "brief idle still late-latches");
    expect(p_idle.commit_deadline_ns == t0 + 32 * R, "brief idle snaps to hardware vblank phase");

    // After >5 s idle: phase considered stale, commits immediately to re-anchor.
    const int64_t t_stale = t0 + R + 6 * kSec;
    FramePlan p_stale = frame_clock_plan(&clock, t_stale, false);
    expect(!p_stale.should_delay, "stale grid (>5s) commits immediately");

    // Already inside render budget window: commits immediately.
    const int64_t t_close = t0 + 2 * R - 500 * kUs;
    FramePlan p_close = frame_clock_plan(&clock, t_close, false);
    expect(!p_close.should_delay, "inside render budget commits immediately");
}

void test_bypass_and_vrr() {
    const int64_t R = refresh_ns_from_mhz(144000);
    FrameClock clock;
    frame_clock_init(&clock, R);

    const int64_t t0 = 5 * kSec;
    frame_clock_on_present(&clock, 1, true, t0, R, 500 * kUs, false);

    // Tearing / VRR bypass skips late-latching and samples animations at now.
    FramePlan pb = frame_clock_plan(&clock, t0 + 100 * kUs, /*bypass=*/true);
    expect(!pb.should_delay, "bypass skips late latching");
    expect(pb.predicted_present_ns == t0 + 100 * kUs, "bypass predicts immediate present");

    // VRR present event must not overwrite fixed-grid phase or inflate margin.
    const int64_t margin_before = clock.safety_margin_ns;
    frame_clock_on_commit(&clock, 2, t0 + 100 * kUs, t0 + 300 * kUs,
                          t0 + R, t0 + R, true, false);
    frame_clock_on_present(&clock, 2, true, t0 + 3 * R, R, 400 * kUs, /*vrr_active=*/true);
    expect(clock.last_present_ns == t0, "vrr present does not corrupt fixed vblank grid");
    expect(clock.safety_margin_ns == margin_before, "vrr present does not widen margin");

    // Unpresented event clears pending commit without touching grid or margin.
    frame_clock_on_commit(&clock, 3, t0 + 1 * kMs, t0 + 1200 * kUs, t0 + R, t0 + R, true, false);
    frame_clock_on_present(&clock, 3, /*presented=*/false, t0 + 4 * R, R, -1, false);
    expect(!clock.has_pending_commit, "presented=false clears pending commit");
    expect(clock.last_present_ns == t0, "presented=false keeps last_present_ns");
    expect(clock.safety_margin_ns == margin_before, "presented=false keeps margin");
}

void test_rolling_cost_window() {
    const int64_t R = refresh_ns_from_mhz(60000);
    FrameClock clock;
    frame_clock_init(&clock, R);

    const int64_t t0 = 2 * kSec;
    frame_clock_record_cost(&clock, t0, 4 * kMs);
    frame_clock_record_cost(&clock, t0 + 200 * kMs, 1 * kMs);
    expect(frame_clock_worst_cost_ns(&clock, t0 + 500 * kMs) == 4 * kMs,
           "1 s window retains 4 ms peak");

    // After 1.0 s (10 buckets), the 4 ms spike ages out and 1 ms remains.
    expect(frame_clock_worst_cost_ns(&clock, t0 + 1'050 * kMs) == 1 * kMs,
           "4 ms spike ages out after 1 s");

    // Clamping: huge stall is capped to refresh_ns, not unbounded.
    frame_clock_record_cost(&clock, t0 + 1'100 * kMs, 250 * kMs);
    expect(frame_clock_worst_cost_ns(&clock, t0 + 1'100 * kMs) == R,
           "cost clamped to refresh interval");
}

void test_adaptive_margin_miss_and_decay() {
    const int64_t R = refresh_ns_from_mhz(60000);
    FrameClock clock;
    frame_clock_init(&clock, R);

    int64_t t = 1 * kSec;
    frame_clock_on_present(&clock, 1, true, t, R, 500 * kUs, false);
    const int64_t initial_margin = clock.safety_margin_ns;

    // Simulate a late-latched frame that misses by 1 vblank (with tight headroom so
    // it's classified as a real miss, not fixed pipeline latency).
    FramePlan p = frame_clock_plan(&clock, t + 100 * kUs, false);
    expect(p.should_delay, "late-latched before miss");
    frame_clock_on_commit(&clock, 2, p.wake_time_ns, p.commit_deadline_ns - 500 * kUs,
                          p.commit_deadline_ns, p.predicted_present_ns, true, false);
    frame_clock_on_present(&clock, 2, true, p.predicted_present_ns + R, R, 3 * kMs, false);

    expect(clock.missed_vblanks == 1, "miss counted");
    expect(clock.safety_margin_ns > initial_margin, "miss widens safety margin");
    expect(clock.extra_latency_vblanks == 0, "single tight miss does not add pipeline latency");

    // Clean hits decay the safety margin gradually toward floor.
    const int64_t widened = clock.safety_margin_ns;
    t = p.predicted_present_ns + R;
    for (uint32_t seq = 3; seq < 60; ++seq) {
        FramePlan hit = frame_clock_plan(&clock, t + 100 * kUs, false);
        frame_clock_on_commit(&clock, seq, hit.wake_time_ns, hit.wake_time_ns + 500 * kUs,
                              hit.commit_deadline_ns, hit.predicted_present_ns,
                              hit.should_delay, false);
        t = hit.predicted_present_ns;
        frame_clock_on_present(&clock, seq, true, t, R, 500 * kUs, false);
    }
    expect(clock.safety_margin_ns < widened, "clean hits decay safety margin");
    expect(clock.safety_margin_ns == 1 * kMs, "margin decays to 1 ms floor at 60 Hz");
}

void test_multi_vblank_pipeline_latency_learning() {
    const int64_t R = refresh_ns_from_mhz(60000);
    FrameClock clock;
    frame_clock_init(&clock, R);

    int64_t vblank = 3 * kSec;
    frame_clock_on_present(&clock, 1, true, vblank, R, 400 * kUs, false);

    // Simulate a nested backend that consistently presents 1 extra vblank later
    // even though rendering takes only 400 us.
    for (uint32_t seq = 2; seq <= 12; ++seq) {
        const int64_t now = vblank + 100 * kUs;
        FramePlan plan = frame_clock_plan(&clock, now, false);
        const int64_t start = plan.should_delay ? plan.wake_time_ns : now;
        frame_clock_on_commit(&clock, seq, start, start + 400 * kUs,
                              plan.commit_deadline_ns, plan.predicted_present_ns,
                              plan.should_delay, false);
        // Host always presents 1 extra vblank after commit_deadline_ns.
        vblank = plan.commit_deadline_ns + R;
        frame_clock_on_present(&clock, seq, true, vblank, R, 400 * kUs, false);
    }

    expect(clock.extra_latency_vblanks == 1, "learned 1-vblank fixed host latency");

    // Next frame should predict commit_deadline + 1*R and land as a clean hit.
    const uint64_t misses_before = clock.missed_vblanks;
    FramePlan steady = frame_clock_plan(&clock, vblank + 100 * kUs, false);
    expect(steady.predicted_present_ns == steady.commit_deadline_ns + R,
           "predicted_present_ns includes learned pipeline latency");
    frame_clock_on_commit(&clock, 13, steady.wake_time_ns, steady.wake_time_ns + 400 * kUs,
                          steady.commit_deadline_ns, steady.predicted_present_ns,
                          steady.should_delay, false);
    vblank = steady.commit_deadline_ns + R;
    frame_clock_on_present(&clock, 13, true, vblank, R, 400 * kUs, false);
    expect(clock.missed_vblanks == misses_before, "steady nested frame is a clean hit");

    // If host latency drops back to 0 extra vblanks (e.g. direct scanout), clock adapts down.
    FramePlan early = frame_clock_plan(&clock, vblank + 100 * kUs, false);
    frame_clock_on_commit(&clock, 14, early.wake_time_ns, early.wake_time_ns + 400 * kUs,
                          early.commit_deadline_ns, early.predicted_present_ns,
                          early.should_delay, false);
    vblank = early.commit_deadline_ns;
    frame_clock_on_present(&clock, 14, true, vblank, R, 400 * kUs, false);
    expect(clock.extra_latency_vblanks == 0, "early present reduces learned pipeline latency");
}

void test_refresh_rate_switch() {
    const int64_t R60 = refresh_ns_from_mhz(60000);
    const int64_t R240 = refresh_ns_from_mhz(240000);
    FrameClock clock;
    frame_clock_init(&clock, R60);
    clock.has_present = true;
    clock.last_present_ns = 1 * kSec;
    clock.extra_latency_vblanks = 2;

    frame_clock_set_refresh(&clock, R240);
    expect(clock.refresh_ns == R240, "refresh updated to 240 Hz");
    expect(!clock.has_present, "mode switch clears stale vblank phase");
    expect(clock.extra_latency_vblanks == 0, "mode switch resets pipeline latency");
    expect(clock.safety_margin_ns <= (R240 * 3) / 4, "margin clamped for 240 Hz");
}

} // namespace

int main() {
    test_conversions();
    test_unanchored_and_anchored_grid();
    test_bypass_and_vrr();
    test_rolling_cost_window();
    test_adaptive_margin_miss_and_decay();
    test_multi_vblank_pipeline_latency_learning();
    test_refresh_rate_switch();
    return failures == 0 ? 0 : 1;
}
