// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Socket-holding crash-recovery supervisor (`biome --supervise`).
// Intentionally free of Qt, wlroots, and DRM dependencies.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <sys/types.h>

// Non-restartable child exit status (lock-state verification failure, bad handoff
// args, unsupported GPU/backend/renderer/allocator). Matches EX_CONFIG.
inline constexpr int kBiomeExitFatal = 78;

inline constexpr const char *kCrashIncidentFilename = "biome-crash-incident";
inline constexpr int64_t kCrashLoopWindowMs = 60000;
inline constexpr size_t kCrashLoopLimit = 3;

// Sliding-window crash-loop detector (3 crashes within 60 s ends the session).
struct CrashLoopTracker {
    static constexpr size_t kCap = kCrashLoopLimit;

    int64_t times_ms[kCap] = {};
    size_t count = 0;

    // Records a crash at now_ms; returns true once kCrashLoopLimit crashes fall
    // within kCrashLoopWindowMs.
    bool record_crash(int64_t now_ms);
};

// Holds the verified XDG_RUNTIME_DIR fd, wayland-N.lock flock fd, and bound
// listening Wayland socket fd across compositor restarts.
struct RuntimeSocket {
    int runtime_fd = -1;
    int lock_fd = -1;
    int socket_fd = -1;
    char display_name[32] = {};
};

bool supervisor_acquire_runtime_socket(const char *runtime_dir, RuntimeSocket *out);
void supervisor_release_runtime_socket(RuntimeSocket *sock);

// Atomically writes a 0600 crash marker in runtime_fd, coalescing count while an
// earlier unclaimed marker from the same supervisor_pid is still present.
bool supervisor_write_incident_marker(int runtime_fd, const char *display_name,
                                      pid_t supervisor_pid, int exit_status,
                                      int term_signal, int64_t epoch_sec);

// Parses PPid and state char from /proc/<pid>/stat (handles spaces/parens in comm).
bool parse_proc_stat_ppid(std::string_view stat_content, pid_t *out_ppid,
                          char *out_state = nullptr);

// Scans proc_root with raw SYS_getdents64 + read (zero heap allocation) for
// non-zombie descendants of root_pid.
size_t collect_proc_descendants(pid_t root_pid, pid_t *out_pids, size_t max_pids,
                                const char *proc_root = "/proc");

// Entry point for `biome --supervise [-s <cmd>]`.
int supervisor_run(const char *argv0, const char *startup_cmd);
