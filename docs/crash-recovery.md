# Compositor Crash Recovery Design Notes (0.7.0)

Pre-implementation notes for `biome --supervise` (Biome 0.7.0 / Forest 0.15.0)
in [`docs/roadmap.md`](roadmap.md). Designed to survive a compositor or GPU
crash while preserving the Biome/Forest decoupling boundary and fail-closed
session lock security.

## Goals

- Keep the Wayland listening socket alive across a Biome crash so Wayland
  clients that support reconnect (Qt 6 / KDE apps via `QT_WAYLAND_RECONNECT=1`)
  stay open and reappear automatically.
- If the session was locked when Biome crashed, ensure the restarted Biome
  comes up **already locked** before any output scans out or any client
  connects.
- Keep Biome completely unaware of Forest's session manager, locker binary,
  or notification UI.

## Supervisor mode (`biome --supervise -s <session-cmd>`)

A tiny, wlroots-free / GPU-free C++ supervisor path entered early in `main()`
before initializing wlroots, Qt, or DRM:

1. **Process identity & signals:** Rename `/proc/<pid>/comm` to
   `biome-supervise` via `prctl(PR_SET_NAME)` so `pkill -x biome` targets only
   the compositor child and never kills the session supervisor. Block
   `SIGTERM`/`SIGINT`/`SIGHUP`/`SIGCHLD` (with no-op handlers, never `SIG_IGN`)
   and drive the wait loop via `sigtimedwait()`.
2. **Socket ownership & handoff:**
   - Open and verify a private `XDG_RUNTIME_DIR` fd (`runtime_fd`).
   - Probe `wayland-0..31`, acquire `wayland-N.lock` (`O_NOFOLLOW`, `fstat`
     regular-file + UID check, `flock(LOCK_EX | LOCK_NB)`), unlink only a
     UID-owned stale socket, bind via `/proc/self/fd/<runtime_fd>/wayland-N`,
     and `listen()`. Keep `socket_fd` and `lock_fd` open until session exit.
   - Before each compositor `execv()`, clear `FD_CLOEXEC` on `socket_fd`,
     `runtime_fd`, and `lock_state_fd`, pass them via dedicated arguments/env
     (e.g. `--socket-fd=<N> --display-name=wayland-N --lock-state-fd=<M>`),
     and unset any handoff vars in the child before spawning anything else.
   - Child Biome calls `wl_display_add_socket_fd(server.display, socket_fd)`
     instead of `wl_display_add_socket_auto()`.
3. **`QT_WAYLAND_RECONNECT=1`:**
   - Exported **only** when running under `--supervise` (explicitly unset in
     direct/nested runs so clean exit of a nested Biome does not leave Qt apps
     looping on reconnect).
   - Compositor-launched or session-critical clients that must die and be
     respawned cleanly rather than reconnecting (e.g. `forest-locker`,
     `forest-lockscreen`) unset `QT_WAYLAND_RECONNECT` themselves.
4. **Fail-closed lock state across crashes:**
   - Supervisor allocates a single pre-faulted (`pwrite` one page) sealed
     `memfd` (`MFD_ALLOW_SEALING`, `F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL`).
   - Child Biome verifies the seals and exact page size, `mmap(MAP_SHARED)`s
     it, and immediately `close()`s the fd so no descendant can inherit a
     writable view.
   - `session_lock.cpp` writes `1u` in `handle_new_session_lock()` and `0u` in
     `handle_lock_unlock()` via atomic store into the already-faulted page
     (cannot fail).
   - On restart, if the page reads `1u`, Biome engages
     `server.session_locked = true` and enables `server.layers.session_lock`
     (opaque black cover per output, `lock.active == nullptr`, identical to
     its existing abandoned-lock state) **before** `wlr_backend_start()`, so
     every output is born covered before any client connects.
   - Non-restartable fatal exit codes (e.g. lock-state verification failure,
     unsupported GPU) end the session cleanly rather than restarting unlocked
     or spinning.
5. **Sibling `-s <session-cmd>` lifecycle:**
   - Launch `-s <session-cmd>` (`forest-session`) **once** after the first
     compositor instance signals readiness, as a sibling child of the
     supervisor (not re-spawned when Biome restarts, so XDG autostart apps are
     not launched twice).
   - If `-s` exits (normal logout), terminate Biome cleanly and end the
     session.
   - If Biome crashes, restart Biome on the same socket while `-s` stays
     alive. `forest-session` (switched to `QCoreApplication` in Forest 0.14.0)
     is unaffected by the Wayland disconnect, and its `SupervisedProcess`
     immediately respawns `forest-locker`, whose `LockSupervisor::restore()`
     reads `$XDG_RUNTIME_DIR/forest-locker.locked` and launches
     `forest-lockscreen` to claim Biome's pre-engaged lock via standard
     `ext-session-lock-v1`.
6. **Crash-loop limit & orphan reaping:**
   - Exit cleanly if Biome crashes 3 times within 60 s.
   - Set `prctl(PR_SET_CHILD_SUBREAPER, 1)` on the supervisor; on session end,
     scan `/proc` using raw `SYS_getdents64` + `read` (zero heap allocation,
     OOM-safe) to `SIGTERM` → 2 s grace → `SIGKILL` remaining descendants.
7. **Post-crash incident marker:**
   - Before restarting Biome, supervisor atomically writes a `0600` marker
     file (timestamp, exit status/signal, coalesced count) in
     `$XDG_RUNTIME_DIR` that the shell can claim via atomic rename *after*
     unlock to notify the user and point to logs / `forest-report`.
