// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Per-output late-latching frame clock: tracks the vblank grid from
// wlr_output->events.present, a rolling 1 s worst-case frame cost, an adaptive
// safety margin, and fixed multi-vblank pipeline latency.

#pragma once

#include <cstdint>
#include <ctime>
#include <type_traits>

struct FramePlan {
    bool should_delay = false;
    int64_t wake_time_ns = 0;         // CLOCK_MONOTONIC deadline for timerfd
    int64_t commit_deadline_ns = 0;   // vblank boundary the commit aims to beat
    int64_t predicted_present_ns = 0; // predicted presentation timestamp (for animations)
};

struct FrameClock {
    static constexpr int kCostBuckets = 10; // 10 x 100 ms = 1 s sliding window

    int64_t refresh_ns = 0;
    int64_t last_present_ns = 0;
    bool has_present = false;

    // 100 ms bucketed sliding max; bucket_id stores (now_ns / width) + 1 so 0 means empty.
    int64_t cost_bucket_ns[kCostBuckets] = {};
    int64_t cost_bucket_id[kCostBuckets] = {};

    int64_t safety_margin_ns = 0;

    // Fixed host/driver queue depth beyond a single vblank (nested backends, queued flips).
    int extra_latency_vblanks = 0;
    int consecutive_late = 0;
    int min_consecutive_late_vblanks = 0;

    bool has_pending_commit = false;
    uint32_t pending_commit_seq = 0;
    int64_t pending_commit_start_ns = 0;
    int64_t pending_commit_end_ns = 0;
    int64_t pending_commit_deadline_ns = 0;
    int64_t pending_predicted_present_ns = 0;
    bool pending_used_late_latch = false;
    bool pending_bypass = false;

    uint64_t late_latched_frames = 0;
    uint64_t missed_vblanks = 0;
};

static_assert(std::is_trivially_destructible_v<FrameClock>,
              "FrameClock is embedded in calloc'd BiomeOutput");

int64_t timespec_to_ns(const timespec &ts);
timespec ns_to_timespec(int64_t ns);
int64_t refresh_ns_from_mhz(int32_t refresh_mhz);

void frame_clock_init(FrameClock *clock, int64_t refresh_ns);
void frame_clock_reset(FrameClock *clock, int64_t refresh_ns);
void frame_clock_set_refresh(FrameClock *clock, int64_t refresh_ns);

int64_t frame_clock_worst_cost_ns(const FrameClock *clock, int64_t now_ns);
void frame_clock_record_cost(FrameClock *clock, int64_t now_ns, int64_t duration_ns);

FramePlan frame_clock_plan(const FrameClock *clock, int64_t now_ns, bool bypass);

void frame_clock_on_commit(FrameClock *clock, uint32_t commit_seq,
                           int64_t commit_start_ns, int64_t commit_end_ns,
                           int64_t commit_deadline_ns, int64_t predicted_present_ns,
                           bool used_late_latch, bool bypass);

void frame_clock_on_present(FrameClock *clock, uint32_t commit_seq, bool presented,
                            int64_t when_ns, int64_t event_refresh_ns,
                            int64_t scene_duration_ns, bool vrr_active);
