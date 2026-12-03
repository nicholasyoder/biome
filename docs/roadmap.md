# Biome Roadmap

Biome-focused, forward-looking roadmap, grouped by target release. Releases
are small and frequent (a couple of major items plus easy ones), most urgent
first. Phases 0–5 (skeleton through Forest-shell integration and cutover) are
done — see [`docs/history.md`](history.md) for that narrative and the design
rationale behind it (Decoupling goal, wlroots version pin,
decoration/session-lock invariants, etc.). This file starts from "what's next"
and stays a punch list, not a narrative.

Releases usually ship alongside a Forest release (`forest/docs/roadmap.md`,
same layout), but a Biome-only bugfix release is fine whenever warranted.
Release assignments are a plan: move items between releases freely. Old phase
names (Phase 6/7/8) are kept in headings where code comments reference them.

## Documentation conventions

Keep this file at roadmap altitude: what's planned, current status, one line
of why per item. When an item is actually worked on:

- Settled implementation detail / design rationale that later code needs to
  not regress → add a section to [`docs/architecture-notes.md`](architecture-notes.md)
  (see that file's own intro for what belongs there).
- A substantial workstream's research/postmortem or pre-implementation design
  notes → its own `docs/<topic>.md`, linked from here, rather than inlined.

`roadmap.md` should only change by items being added, re-scoped, or removed
once done (no "done" markers; history lives in git) — not by accumulating
session logs or design discussion.

## Guiding principles

- **Fixed-policy, not user-configurable.** Biome is an opinionated
  single-policy compositor (like a fixed floating WM), not sway/river-style
  configurable. Don't read gaps below as "add a config option" — they're
  about protocol/feature coverage, not policy flexibility.
- **Decoupling goal.** Default to standard Wayland protocols/interfaces for
  anything crossing the Biome/Forest boundary; a Biome-specific or
  Forest-specific shortcut needs justification, not just convenience. Full
  reasoning in `docs/history.md`'s "Decoupling goal" section (2026-08-22).

## 0.6.0 — security, protocols & quick wins (with Forest 0.14.0)

- **GPU reset recovery (`renderer->events.lost`).** A VRAM-exhaustion ring
  reset (local LLM, 2026-12-03) left Biome rendering into a dead GLES2 context
  and the session frozen. On `lost`, recreate the renderer and allocator,
  re-init outputs and the scene renderer, then destroy the old ones, as sway
  does. Rate-limit `GL_CONTEXT_LOST` logging (62 MB `biome.log` in minutes).
- **`security-context-v1` & privileged global filtering** ([detail](security-hardening.md#global-filtering)).
  Withhold privileged globals (capture, toplevel/workspace, data-control,
  virtual input, output/power/gamma, layer-shell, session-lock, idle,
  security-context) from sandboxed clients and Xwayland via
  `wl_display_set_global_filter`, with a fail-closed `SO_PEERPIDFD` +
  Flatpak/Snap `/proc` fallback and `xwayland_shell_v1` isolation.
- **Lock, overlay & untrusted-input hardening** ([detail](security-hardening.md#lock-and-input-hardening)).
  Reject `request_start_drag` while locked; reject new per-toplevel capture
  requests and revoke active capture sources on lock; suppress non-VT global
  shortcuts while an exclusive `overlay` layer surface holds focus; harden
  `app_icon` loading against path traversal, FIFO/device opens, and oversized
  icons.
- **Explicit sync (`linux-drm-syncobj-v1`).** Create
  `wlr_linux_drm_syncobj_manager_v1` when renderer/backend expose timeline
  sync; wlroots 0.20 `wlr_scene` already wires acquire/release timelines end
  to end. Prerequisite for smooth Vulkan/NVIDIA gaming and frame pacing.
- **Standard protocol quick wins.** Add
  `zwp_keyboard_shortcuts_inhibit_manager_v1` (VMs, RDP/VNC, shortcut
  recorders), bump `wl_compositor` from v5 to v6 (`preferred_buffer_scale` /
  `preferred_buffer_transform`), enable `color-representation-v1` (accurate
  YUV/alpha video semantics).
- **Urgent on rejected activation tokens.** Intercept `xdg_activation_v1.activate`
  for unknown/expired tokens via `wl_display_add_protocol_logger()` and mark
  the target toplevel urgent without patching wlroots.
- **Atomic `wlr_scene` gamma, highest-Hz mode & RT scheduling.** Switch
  `gamma.cpp` from standalone `wlr_output_commit_state` to
  `wlr_scene_set_gamma_control_manager_v1()`; default unconfigured outputs to
  the highest refresh rate at their preferred resolution; set best-effort
  `SCHED_RR | SCHED_RESET_ON_FORK` on the compositor thread.
- **Xwayland reliability & cursor `RESOURCE_MANAGER`.** Add `_BIOME_WAKE`
  root-property xcb queue drain on Xwayland ready/new surface, async pre-map
  `_NET_WM_STATE` fullscreen read, Wine `_WINE_HWND_STYLE` fullscreen exit
  handling, and `XCB_PROP_MODE_APPEND` of `Xcursor.theme`/`Xcursor.size`
  (preserving cursor source state across live cursor reloads).
- **WM & keyboard polish.** Alt+Tab 100 ms quick-switch delay (no flash on
  fast tap), `Esc` to cancel, and focus-aware initial index (don't skip the
  MRU window when nothing is focused); 8 px invisible outside resize borders
  around decorations; shared Caps Lock / Num Lock state and LEDs across
  physical keyboards; non-Latin / physical-keycode fallback in `trigger.cpp`.
- **Testing & hardening.** Enable headless integration tests in `biome.spec`
  `%check`, promote the `GlobalShortcuts` portal test into CTest, add
  `LINKER:-z,relro,-z,now` and `CMAKE_EXPORT_COMPILE_COMMANDS=ON` in CMake,
  and add deterministic replayable fuzz targets (`trigger`, `app_icon`,
  `output_config`).

## 0.7.0 — crash recovery, Vulkan renderer, VRR & DPI (with Forest 0.15.0)

- **Compositor crash recovery (`biome --supervise`)** ([detail](crash-recovery.md)).
  Tiny socket-holding supervisor keeping `wayland-N` + `.lock` open across
  compositor restarts, sealed 1-page `lock-state` `memfd` engaging the black
  lock layer before `wlr_backend_start()` if crashed while locked,
  `QT_WAYLAND_RECONNECT=1` when supervised, 3-in-60 s crash-loop cap,
  `PR_SET_CHILD_SUBREAPER` orphan cleanup, and single-launch sibling `-s`
  session lifecycle.
- **Prefer wlroots' built-in Vulkan renderer (`wlr_vk_renderer`).** Try
  `wlr_vk_renderer` first (falling back to `wlr_renderer_autocreate()` /
  GLES2/pixman unless `WLR_RENDERER` is set). Unlocks hardware input/output
  color transforms and `wlr_scene` shader gamma fallback without maintaining
  a custom renderer; validate across AMD, Intel, NVIDIA, and VMs.
- **`color-management-v1` / HDR.** Adopt wlroots 0.20's color-management
  protocol (`wlr_scene_set_color_manager_v1`) once `wlr_vk_renderer` is
  validated.
- **Variable Refresh Rate (VRR / adaptive sync).** Auto-enable adaptive sync
  when a visible fullscreen toplevel sits on an output (caching unsupported
  outputs so they aren't re-tested every frame), plus `OutputConfig`
  persistence for `wlr-output-management-v1` adaptive-sync requests.
- **Automatic EDID-DPI default scaling.** Pick a 25%-step default scale in
  `[1.0, 3.0]` on first connect of an unconfigured HiDPI output (96 DPI
  external / 105.6 DPI internal, with diagonal and aspect-ratio sanity guards
  so lying TVs stay at `1.0`).

## 0.8.0 — frame pacing, WM hotkeys & input (Phase 7/8, with Forest 0.16.0)

- **Per-output frame pacing & slow-app fence gating** ([detail](frame-pacing.md)).
  Per-output `timerfd` late-latching frame clock (`wlr_output->events.present`
  + `wlr_scene_timer`, bypassed for tearing / VRR direct scanout) plus
  `wlr_surface_lock_pending` commit fence gating on unsignaled explicit-sync
  timelines so a slow client cannot stall cursor motion or other windows.
- **Configurable WM hotkeys & touchpad gestures (needs design with Forest).**
  Add window management actions (`Super+Arrows` 12-column snapping / maximize
  / minimize, `Alt+F4` close, `Alt+Space` window menu, `Super+drag` /
  `Super+right-drag` move/resize) while keeping them visible and configurable
  in Forest's Hotkeys settings without breaking decoupling; plus 3-finger
  touchpad swipe gestures respecting `keyboard-shortcuts-inhibit` and session
  lock.
- **Tablet input (`tablet-v2`).** Pen/stylus support (`cursor.cpp` notes this
  explicitly). Affects Krita/GIMP and 2-in-1 hardware.
- **IME / text input (`text-input-v3`, `input-method-unstable-v1`).** CJK
  input method support and on-screen-keyboard text injection path.
- **Headless Python functional harness & fractional-scale sharpness test.**
  Move new functional scenarios onto a stdlib-Python `PrivateBus` harness
  over standard Wayland protocols (`virtual-input`, `foreign-toplevel`,
  `ext-image-copy-capture`) and add a CPU-pixman fractional-scale 1:1
  sharpness check across scales `1`–`2`.

## Later (unscheduled)

- **Explicit window state and backend ops** ([detail](review-2026-11.md#toplevel-state)).
  One state-apply path instead of four; xdg/Xwayland ops table.
- **Live `[Keyboard]` config reload.** Read XKB layout/variant/options and
  repeat rate/delay from `Biome.conf` (reloaded live via `watch_path()`, with
  `localectl` `00-keyboard.conf` fallback) to back Forest's Keyboard settings
  page.
- **Sticky keys.** Compositor-side accessibility modifier latch/lock in
  `core/input.cpp` (with virtual-keyboard guard).
- **Physical-pixel Xwayland scaling at fractional scales.** Let X11/Proton
  games run at native monitor pixels on 125%/150% outputs; track upstream
  wlroots Xwayland scaling support (and pair with `Xft.dpi` in
  `RESOURCE_MANAGER` only once Xwayland runs in physical pixels).
- **Per-window urgency in the taskbar.** Biome marks windows urgent
  (decoration, switcher, `ext-workspace-v1` workspace state), but
  `wlr-foreign-toplevel-management` v3 has no urgent state to tell Forest's
  windowlist. Wait for a standard (wlr-protocols MR !129, or
  `ext-foreign-toplevel-state` leaving draft) rather than add a
  Biome-specific channel.
- **Keep powered-off outputs off across output-management applies.**
  `output_power_wake_all()` lights every blanked output before a modeset,
  since wlroots refuses a modeset on a disabled output. Test the config, apply
  positions now, and defer an off output's mode/scale/transform to its
  power-on. Forest never applies while blanked; this covers other clients.
- **Displays settings: per-output RGB range.** `rgb_range` is hand-edited in
  `Biome.conf` only. No standard protocol carries it (wlr-output-management
  has no such field), so a Forest control needs a Biome-specific mechanism;
  revisit when there's a concrete need.
- **GlobalShortcuts consent / configuration UI.** Today every
  `BindShortcuts` request is auto-accepted unless its trigger collides with
  a built-in or another binding. A real consent dialog needs a Wayland
  surface (layer-shell overlay, or a Forest-provided dialog over an IPC
  path), persisted per-app decisions, and would back `ConfigureShortcuts`
  (currently "not supported"). Open question: whether Biome or Forest owns
  the UI, given the decoupling goal.
