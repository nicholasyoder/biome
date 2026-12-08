// SPDX-License-Identifier: LGPL-3.0-or-later

#include "core/frame_clock.h"

#include <algorithm>
#include <cstdlib>

namespace {

constexpr int64_t kNsPerUs = 1'000LL;
constexpr int64_t kNsPerMs = 1'000'000LL;
constexpr int64_t kNsPerSec = 1'000'000'000LL;

constexpr int64_t kMinValidRefreshNs = 1 * kNsPerMs;   // 1000 Hz
constexpr int64_t kMaxValidRefreshNs = 100 * kNsPerMs; // 10 Hz
constexpr int64_t kGridStaleNs = 5 * kNsPerSec;        // re-anchor phase after long idle

constexpr int64_t kBucketWidthNs = 100 * kNsPerMs;
constexpr int64_t kDefaultCostNs = 1'500 * kNsPerUs;
constexpr int64_t kMinMarginFloorNs = 1'000 * kNsPerUs;
constexpr int64_t kInitialMarginNs = 1'500 * kNsPerUs;
constexpr int64_t kMissPenaltyNs = 1'000 * kNsPerUs;
constexpr int64_t kHitDecayNs = 50 * kNsPerUs;
constexpr int64_t kMinTimerDelayNs = 250 * kNsPerUs;

constexpr int kMaxExtraLatencyVblanks = 3;
constexpr int kLearnLatencyThreshold = 3;

int64_t sanitize_refresh_ns(int64_t refresh_ns) {
    if (refresh_ns < kMinValidRefreshNs || refresh_ns > kMaxValidRefreshNs) {
        return 0;
    }
    return refresh_ns;
}

int64_t min_margin_ns(int64_t refresh_ns) {
    return std::min(kMinMarginFloorNs, refresh_ns / 4);
}

int64_t max_margin_ns(int64_t refresh_ns) {
    return (refresh_ns * 3) / 4;
}

int64_t initial_margin_ns(int64_t refresh_ns) {
    return std::clamp(kInitialMarginNs, min_margin_ns(refresh_ns), max_margin_ns(refresh_ns));
}

} // namespace

int64_t timespec_to_ns(const timespec &ts) {
    return static_cast<int64_t>(ts.tv_sec) * kNsPerSec + static_cast<int64_t>(ts.tv_nsec);
}

timespec ns_to_timespec(int64_t ns) {
    if (ns <= 0) {
        return timespec{0, 0};
    }
    return timespec{static_cast<time_t>(ns / kNsPerSec), static_cast<long>(ns % kNsPerSec)};
}

int64_t refresh_ns_from_mhz(int32_t refresh_mhz) {
    if (refresh_mhz <= 0) {
        return 0;
    }
    return sanitize_refresh_ns(1'000'000'000'000LL / static_cast<int64_t>(refresh_mhz));
}

void frame_clock_init(FrameClock *clock, int64_t refresh_ns) {
    *clock = FrameClock{};
    clock->refresh_ns = sanitize_refresh_ns(refresh_ns);
    if (clock->refresh_ns > 0) {
        clock->safety_margin_ns = initial_margin_ns(clock->refresh_ns);
    }
}

void frame_clock_reset(FrameClock *clock, int64_t refresh_ns) {
    frame_clock_init(clock, refresh_ns);
}

void frame_clock_set_refresh(FrameClock *clock, int64_t refresh_ns) {
    const int64_t next = sanitize_refresh_ns(refresh_ns);
    if (next == clock->refresh_ns) {
        return;
    }
    if (next == 0) {
        clock->refresh_ns = 0;
        clock->has_present = false;
        clock->has_pending_commit = false;
        clock->safety_margin_ns = 0;
        return;
    }
    if (clock->refresh_ns == 0 ||
        std::llabs(next - clock->refresh_ns) * 100 > clock->refresh_ns) {
        clock->has_present = false;
        clock->has_pending_commit = false;
        clock->extra_latency_vblanks = 0;
        clock->consecutive_late = 0;
        clock->min_consecutive_late_vblanks = 0;
        clock->safety_margin_ns = initial_margin_ns(next);
    } else {
        clock->safety_margin_ns =
            std::clamp(clock->safety_margin_ns, min_margin_ns(next), max_margin_ns(next));
    }
    clock->refresh_ns = next;
}

int64_t frame_clock_worst_cost_ns(const FrameClock *clock, int64_t now_ns) {
    const int64_t cur_id = now_ns >= 0 ? (now_ns / kBucketWidthNs) + 1 : 0;
    int64_t worst = 0;
    bool found = false;
    for (int i = 0; i < FrameClock::kCostBuckets; ++i) {
        const int64_t id = clock->cost_bucket_id[i];
        if (id > 0 && cur_id >= id && (cur_id - id) < FrameClock::kCostBuckets) {
            worst = std::max(worst, clock->cost_bucket_ns[i]);
            found = true;
        }
    }
    if (!found) {
        return clock->refresh_ns > 0
            ? std::min(kDefaultCostNs, clock->refresh_ns / 4)
            : kDefaultCostNs;
    }
    return worst;
}

void frame_clock_record_cost(FrameClock *clock, int64_t now_ns, int64_t duration_ns) {
    if (now_ns < 0 || duration_ns < 0) {
        return;
    }
    if (clock->refresh_ns > 0) {
        duration_ns = std::min(duration_ns, clock->refresh_ns);
    }
    const int64_t id = (now_ns / kBucketWidthNs) + 1;
    const int slot = static_cast<int>((id - 1) % FrameClock::kCostBuckets);
    if (clock->cost_bucket_id[slot] != id) {
        clock->cost_bucket_id[slot] = id;
        clock->cost_bucket_ns[slot] = duration_ns;
    } else {
        clock->cost_bucket_ns[slot] = std::max(clock->cost_bucket_ns[slot], duration_ns);
    }
}

FramePlan frame_clock_plan(const FrameClock *clock, int64_t now_ns, bool bypass) {
    FramePlan plan{};
    plan.wake_time_ns = now_ns;
    plan.commit_deadline_ns = now_ns;
    plan.predicted_present_ns = now_ns;

    if (clock->refresh_ns <= 0) {
        return plan;
    }

    const int64_t R = clock->refresh_ns;
    const bool grid_fresh = clock->has_present &&
        (now_ns >= clock->last_present_ns
            ? (now_ns - clock->last_present_ns) <= kGridStaleNs
            : (clock->last_present_ns - now_ns) <= R);

    if (bypass) {
        // Tearing / VRR displays refresh on commit rather than on a fixed vblank grid.
        return plan;
    }

    if (!grid_fresh) {
        plan.commit_deadline_ns = now_ns + R;
        plan.predicted_present_ns =
            plan.commit_deadline_ns + static_cast<int64_t>(clock->extra_latency_vblanks) * R;
        return plan;
    }

    int64_t next_vblank_ns = clock->last_present_ns;
    if (now_ns >= clock->last_present_ns) {
        const int64_t periods = (now_ns - clock->last_present_ns) / R + 1;
        next_vblank_ns = clock->last_present_ns + periods * R;
    }

    plan.commit_deadline_ns = next_vblank_ns;
    plan.predicted_present_ns =
        next_vblank_ns + static_cast<int64_t>(clock->extra_latency_vblanks) * R;

    const int64_t budget_ns = frame_clock_worst_cost_ns(clock, now_ns) + clock->safety_margin_ns;
    const int64_t wake_ns = next_vblank_ns - budget_ns;
    if (wake_ns - now_ns >= kMinTimerDelayNs) {
        plan.should_delay = true;
        plan.wake_time_ns = wake_ns;
    }
    return plan;
}

void frame_clock_on_commit(FrameClock *clock, uint32_t commit_seq,
                           int64_t commit_start_ns, int64_t commit_end_ns,
                           int64_t commit_deadline_ns, int64_t predicted_present_ns,
                           bool used_late_latch, bool bypass) {
    clock->has_pending_commit = true;
    clock->pending_commit_seq = commit_seq;
    clock->pending_commit_start_ns = commit_start_ns;
    clock->pending_commit_end_ns = commit_end_ns;
    clock->pending_commit_deadline_ns = commit_deadline_ns;
    clock->pending_predicted_present_ns = predicted_present_ns;
    clock->pending_used_late_latch = used_late_latch;
    clock->pending_bypass = bypass;

    if (used_late_latch) {
        clock->late_latched_frames++;
    }
    if (commit_end_ns >= commit_start_ns) {
        frame_clock_record_cost(clock, commit_end_ns, commit_end_ns - commit_start_ns);
    }
}

void frame_clock_on_present(FrameClock *clock, uint32_t commit_seq, bool presented,
                            int64_t when_ns, int64_t event_refresh_ns,
                            int64_t scene_duration_ns, bool vrr_active) {
    if (event_refresh_ns > 0) {
        frame_clock_set_refresh(clock, event_refresh_ns);
    }

    const bool matched = clock->has_pending_commit && clock->pending_commit_seq == commit_seq;
    if (matched) {
        clock->has_pending_commit = false;
    }

    if (scene_duration_ns >= 0 && when_ns >= 0) {
        frame_clock_record_cost(clock, when_ns, scene_duration_ns);
    }

    if (!presented || vrr_active) {
        return;
    }

    clock->last_present_ns = when_ns;
    clock->has_present = true;

    if (!matched || clock->pending_bypass || clock->refresh_ns <= 0) {
        return;
    }

    const int64_t R = clock->refresh_ns;
    const int64_t error_ns = when_ns - clock->pending_predicted_present_ns;

    if (error_ns > R / 2) {
        const int late_vblanks = static_cast<int>((error_ns + R / 2) / R);
        if (clock->pending_used_late_latch) {
            clock->missed_vblanks++;
            clock->safety_margin_ns =
                std::min(max_margin_ns(R), clock->safety_margin_ns + kMissPenaltyNs);
        }

        // Consistent lateness despite generous pre-vblank headroom and low render
        // cost indicates fixed host/driver queue latency rather than a missed deadline.
        const int64_t cpu_cost = std::max<int64_t>(
            0, clock->pending_commit_end_ns - clock->pending_commit_start_ns);
        const int64_t measured_cost = std::max(cpu_cost, scene_duration_ns >= 0 ? scene_duration_ns : 0);
        const bool had_headroom =
            (clock->pending_commit_deadline_ns - clock->pending_commit_end_ns >= R / 4) &&
            (measured_cost < R / 2);
        if (had_headroom) {
            if (clock->consecutive_late == 0) {
                clock->min_consecutive_late_vblanks = late_vblanks;
            } else {
                clock->min_consecutive_late_vblanks =
                    std::min(clock->min_consecutive_late_vblanks, late_vblanks);
            }
            clock->consecutive_late++;
            if (clock->consecutive_late >= kLearnLatencyThreshold &&
                clock->extra_latency_vblanks < kMaxExtraLatencyVblanks) {
                clock->extra_latency_vblanks = std::min(
                    kMaxExtraLatencyVblanks,
                    clock->extra_latency_vblanks + clock->min_consecutive_late_vblanks);
                clock->consecutive_late = 0;
                clock->min_consecutive_late_vblanks = 0;
                clock->safety_margin_ns = initial_margin_ns(R);
            }
        } else {
            clock->consecutive_late = 0;
            clock->min_consecutive_late_vblanks = 0;
        }
    } else if (error_ns < -(R / 2)) {
        clock->consecutive_late = 0;
        clock->min_consecutive_late_vblanks = 0;
        if (clock->extra_latency_vblanks > 0) {
            const int early_vblanks = static_cast<int>((-error_ns + R / 2) / R);
            clock->extra_latency_vblanks = std::max(0, clock->extra_latency_vblanks - early_vblanks);
        }
    } else {
        clock->consecutive_late = 0;
        clock->min_consecutive_late_vblanks = 0;
        if (clock->pending_used_late_latch) {
            clock->safety_margin_ns =
                std::max(min_margin_ns(R), clock->safety_margin_ns - kHitDecayNs);
        }
    }
}
