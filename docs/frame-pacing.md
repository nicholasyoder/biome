# Frame Pacing & Slow-App Fence Gating Design Notes (0.8.0)

Pre-implementation notes for Biome 0.8.0's frame pacing work in
[`docs/roadmap.md`](roadmap.md). Both parts build on stock wlroots 0.20
`wlr_scene` and require explicit sync (`linux-drm-syncobj-v1`, Biome 0.6.0).

## 1. Per-output late-latching frame clock

Today `output_frame()` (`core/output.cpp`) builds and commits a frame
immediately when `wlr_output.events.frame` fires right after the previous
vblank, adding up to a full refresh period of input-to-photon latency (~15 ms
at 60 Hz, ~4–6 ms at 144–180 Hz).

### Design on wlroots 0.20

- **Vblank grid from `wlr_output->events.present`:** Track actual presentation
  timestamps and refresh intervals per `BiomeOutput`, learning multi-vblank
  latency (important on nested backends and drivers with queued flips) so a
  slow frame is distinguished from fixed host latency.
- **Measured frame cost (`wlr_scene_timer`):** Pass a `wlr_scene_timer` in
  `wlr_scene_output_state_options` to `wlr_scene_output_build_state()` and
  read `wlr_scene_timer_get_duration_ns()` to track a rolling 1-second worst
  case plus an adaptive safety margin (widened after a missed vblank, slowly
  decayed on clean hits).
- **Per-output `timerfd` late latch:** Set `PR_SET_TIMERSLACK=1` and arm a
  per-output `timerfd` on `wl_event_loop` to wake at
  `next_deadline - (cost + margin)` instead of committing immediately on
  `events.frame`.
- **Bypass rules:** Skip late latching and commit immediately when:
  - tearing (`tearing_page_flip`) is active, or
  - VRR direct scanout is active (where the display refreshes on commit).
- **Animation sampling & frame-done discipline:**
  - Sample `layer_shell_fade` progress against the predicted presentation
    timestamp instead of commit-time `CLOCK_MONOTONIC`.
  - Check `wlr_scene_output_needs_frame()` before committing to avoid
    bufferless DRM commits that block until vblank and drag high-Hz outputs
    down to a slower monitor's refresh rate.

## 2. Slow-app commit fence gating

Even with explicit sync, if one client commits a buffer whose GPU rendering
takes 100+ ms to finish, committing that buffer makes the compositor's output
frame wait on its acquire fence—stalling cursor motion and every other window
on the screen.

### Design on wlroots 0.20

- Hook `compositor->events.new_surface` → `surface->events.client_commit`.
- Before letting a pending buffer commit become current, inspect its
  explicit-sync acquire timeline (`wlr_drm_syncobj_timeline_check`):
  - If already signaled, let the commit proceed normally.
  - If unsignaled, lock the pending commit with
    `wlr_surface_lock_pending(surface)` and attach a
    `wlr_drm_syncobj_timeline_waiter` on `wl_event_loop`.
  - When the fence signals, call `wlr_surface_unlock_cached(surface, seq)` so
    the new frame presents on the next vblank; clean up the waiter cleanly on
    surface destroy or superseded commit.
- **Result:** While the slow app's GPU work finishes, the output keeps
  presenting the app's previous completed buffer while the cursor, animations,
  and all other windows stay on vblank.
- **wlroots 0.20 caveat to check before implementing:** wlroots 0.20 exposes
  `wlr_linux_drm_syncobj_v1_get_surface_state(surface)` for *current* state
  rather than *pending* state; check whether a newer wlroots 0.20.x/0.21
  release exposes pending sync state publicly, or isolate the single private
  field read (`surface->WLR_PRIVATE.synced`) behind a small shim in
  `core/wlroots.hpp` with a version guard.
- **Scope note:** On `wlr_scene` (where `wlr_client_buffer` keeps textures
  imported until buffer destruction), this primarily benefits explicit-sync
  clients (`linux-drm-syncobj-v1`); implicit-sync dmabufs on amdgpu/RADV can
  still serialize on kernel BO residency regardless of commit holding.
