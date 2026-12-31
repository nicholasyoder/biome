# Architecture Notes

Reference material for design decisions and postmortems that are too
detailed for `docs/roadmap.md`'s roadmap altitude but still explain
load-bearing "why is it built this way" invariants in the current code.
`docs/roadmap.md` stays the authoritative source for current status and open
work; `docs/history.md` has the original phase-by-phase narrative; this file
is where the reasoning behind specific pieces of code lives once it's
settled, so a future change doesn't have to re-derive it or accidentally
regress an invariant nothing else documents.

## Module state and teardown (`core/server.h`, `core/main.cpp`)

Each subsystem's globals, listeners and flags live in its own struct embedded
in `BiomeServer` (`server->lock`, `server->pointer`, ...; module-private types
behind an owned pointer, like `server->keys`). Listener-bearing structs are
`static_assert`ed standard-layout, so handlers recover the server through
`biome_server_from()` without `-Winvalid-offsetof`; no `unordered_map`/`set`
in them. Each module has an `X_finish()` that removes its listeners; `teardown()`
calls them in reverse init order, except that the backend goes first (its
`output_destroy()` still needs the scene, cursor and renderer). wlroots asserts
on any listener left on a destroyed object, so a new listener needs its removal
in that module's `X_finish()`. `tests/integration/` covers teardown headless.

## Explicit sync (`core/main.cpp`, `desktop/layer_shell_fade.cpp`)

`wlr_linux_drm_syncobj_manager_v1` is created when the renderer exposes a DRM
FD and both `renderer->features.timeline` and `backend->features.timeline` are
true (left unadvertised on pixman or backends without timeline sync).

- `wlr_scene` and `wlr_cursor` wire acquire/release timelines end to end;
  `layer_shell_fade.cpp` forwards `state.wait_timeline` from its background
  snapshot capture and `acquire_timeline` for live fading surfaces so
  off-scene render passes stay synchronized under renderers that skip implicit
  sync.
- wlroots dups `drm_fd` internally and frees the manager on `wl_display`
  destroy, so it survives GPU reset recovery (`core/renderer.cpp`) and tears
  down after `wl_display_destroy_clients()`.
- Unprivileged global: exposed to sandboxed clients and Xwayland.

## Surface hints & color representation (`core/main.cpp`)

- **`wl_compositor` v6:** `wlr_scene` and `wlr_cursor` emit
  `preferred_buffer_scale` (and `preferred_buffer_transform` when
  `linux_dmabuf` scanout feedback is active) automatically once v6 is
  advertised.
- **`color-representation-v1`:** `wlr_color_representation_manager_v1_create_with_renderer()`
  snapshots the renderer's `color_encodings` at startup (no retained renderer
  pointer, so it survives GPU reset recovery and cleans up on display destroy)
  and `wlr_scene` forwards per-surface encoding/range automatically. Unprivileged
  global: exposed to sandboxed video players and browsers.

## Color management & HDR (`core/output_color.cpp`, `core/output.cpp`)

- **`color-management-v1`** is advertised only when the renderer has
  `input_color_transform` (Vulkan); `wlr_scene` then handles per-surface
  descriptions and preferred-description feedback.
- **HDR is opt-in** (`[Outputs] <name>\hdr=true`): many HDR-capable panels look
  worse in HDR mode. It needs BT.2020 and PQ in the EDID.
- **The image description must go through `wlr_scene_output_build_state()`.**
  The scene computes its SDR->PQ transform only when the state it builds carries
  the description, and skips it on direct scanout. So `output_commit_scene()`
  adds it to the first frame of each new scene output (`hdr_applied`), with
  attach-render locked. Committing it separately shows SDR values as PQ.
- **ScanoutSnapshot fades fall back to Opacity** on HDR outputs: the snapshot
  is already PQ-encoded and would be converted again.

## Configurable built-ins (`core/keybinding_table.{h,cpp}`)

The set of actions is fixed; only their triggers are configurable, via
`[Keybindings] <id>=<trigger>` (empty unbinds, live-reloaded). One table feeds
both the bindings and, through a build-time generator, the installed
`/usr/share/compositor-keybindings/biome.json`, which tells any shell's
settings app what it can rebind and where to write it:

- `service`: bus name owned while this compositor runs, so a shell can ignore
  the file otherwise.
- `config` (relative to `$XDG_CONFIG_HOME`) and `group`: where overrides go.
  `dropins`: directory whose `*.conf` override the defaults.
- `actions`: `id`, `description`, default `trigger` (empty = unbound).
  `reserved`: fixed triggers (Alt+Tab).

GNOME's `gnome-control-center/keybindings` XML is the precedent. Action ids are
config keys, so never rename one. Window actions apply to `activated_toplevel`;
with none (a panel has focus) the key goes to the client.

Super+left/right-drag moves/resizes and isn't configurable. The press never
reaches the client, and any pointer press cancels a pending bare-Super tap.

## Keyboard shortcuts inhibit (`core/input.cpp`, `core/keybindings.cpp`)

`wlr_keyboard_shortcuts_inhibit_v1_create()` activates every new inhibitor
immediately (`wlr_keyboard_shortcuts_inhibitor_v1_activate()`), matching
sway/KWin policy.

- When the seat's focused mapped surface holds an active inhibitor,
  `shortcuts_suppressed()` suppresses non-VT shortcuts (built-ins, Alt-Tab
  start, `GlobalShortcuts` bindings, bare-modifier taps) while leaving VT
  switching (`XF86Switch_VT_1..12`), an already-active switcher, and an open
  compositor window menu unaffected.
- Focus loss restores shortcuts without emitting `inactive` (per protocol);
  inhibition resumes automatically on refocus and ends when the inhibitor or
  surface is destroyed.
- Unprivileged global: exposed to sandboxed VM, RDP/VNC, and remote-desktop
  clients.

## GPU reset recovery & log rate-limiting (`core/renderer.cpp`, `core/log.cpp`)

- **Vulkan-first renderer selection (`renderer_create()`):** when `WLR_RENDERER`
  is unset and `WLR_RENDERER_FORCE_SOFTWARE` is not `1`, Biome tries
  `wlr_vk_renderer_create_with_drm_fd()` first (using `WLR_RENDER_DRM_DEVICE`,
  else `wlr_backend_get_drm_fd()`, else the first DRM render node when the
  backend supports `WLR_BUFFER_CAP_DMABUF`, honoring `WLR_RENDER_NO_EXPLICIT_SYNC=1`)
  and pairs it with `wlr_allocator_autocreate()`. If Vulkan or its allocator
  fails (e.g. GPUs/VMs without a matching Vulkan ICD), it falls back to
  `wlr_renderer_autocreate()`. Both startup and GPU reset recovery share this
  path, so recovery stays on Vulkan.
- **Vulkan invariants:** `wlr_vk_renderer` rejects implicit modifiers
  (`DRM_FORMAT_MOD_INVALID`), so `desktop/layer_shell_fade.cpp` allocates
  scanout fade swapchains and frozen textures from explicit renderer/display
  format-modifier sets (`DRM_FORMAT_MOD_INVALID` only as last resort for
  pixman/SHM). In wlroots 0.20.2, `vulkan_sync_render_pass_release()`
  dereferences `texture->buffer` (NULL) when a non-dmabuf texture carries a
  `wait_timeline` in a pass without `signal_timeline` (headless, window
  capture, fade passes); `core/commit_fence.cpp` clears `acquire_timeline` on
  `surface.commit` for non-dmabuf buffers after gating has already completed.

`renderer_recovery_init()` listens on `renderer->events.lost` and defers
recovery to an idle callback (the signal fires mid-pass inside the dead
renderer). On recovery, Biome creates a fresh renderer and allocator (retrying
with exponential backoff up to 5 s if the GPU is still resetting), cancels
in-flight scanout fades (whose swapchains and textures belong to the old
allocator/renderer), moves the `lost` listener, re-binds `wlr_compositor` and
every `wlr_output`, and resets per-toplevel `ext-image-copy-capture` sources
(whose internal `scene_node_source` holds a private `wlr_output` pointing at
the old allocator/renderer) before destroying the old allocator and renderer.

- **Re-uploading compositor buffers:** `wlr_scene` drops its lock on CPU-backed
  `QtBuffer`s immediately after texture upload, and destroying the old renderer
  evicts those textures (and output cursor textures). After teardown of the old
  renderer, Biome re-renders all window decorations and an open switcher,
  dismisses transient overlays (window menu, snap preview, touch-identify),
  re-applies the active xcursor, and schedules a frame on every enabled output.
- **Log rate-limiting:** `core/log.cpp` installs a custom `wlr_log` callback
  (`ContextLostLogLimiter`) that allows a short burst (5 lines per 5 s window)
  of `GL_CONTEXT_LOST` / `EGL_CONTEXT_LOST` / `VK_ERROR_DEVICE_LOST` /
  `GPU reset (` messages, then suppresses further lines and prints a summary
  count when the window expires, on recovery, or at shutdown.

## Config sources (`core/config.{h,cpp}`)

`/etc/biome/conf.d/*.conf` (filename order), then `~/.config/Biome/Biome.conf`;
later sources replace earlier ones per key, never merge values. Drop-ins are
how a shell package supplies defaults (Forest ships `50-forest.conf`) without
Biome hardcoding shell names. The `/etc/xdg` QSettings fallback is disabled
so conf.d is the only system location.
Biome only ever writes the user file, and only `[Outputs]` (see "Live output
management"). A shell may write `[Theme]` there (Forest's theme page sets
`name`); both sides use `QSettings`, which rewrites the whole file keeping
the other's keys, so comments are lost.

## Session lock (`desktop/session_lock.{h,cpp}`, Phase 3.5)

Wraps `wlr_session_lock_manager_v1`. Occlusion comes from the fixed layer
stack (`core/layers.cpp`): `layers.session_lock` is the last of the fixed
trees `scene_layers_init()` creates and is enabled only while locked. Each
output has its lock tree there with an opaque full-output rect (created at
output-add, so a hotplugged monitor is covered from its first frame) and
the client's lock surface. Toplevels (including fullscreen ones and
Xwayland override-redirect surfaces) and layer surfaces live in lower
trees, so they're hidden and unhittable while locked without any
per-surface lock check. So do the switcher, window menu and drag icon
(`layers.osd`); lock start also cancels the switcher and ends seat grabs,
and the menu refuses to open while locked.

Keyboard: see "Keyboard-focus chokepoint". Keybindings, the switcher and
modifier taps are gated while locked except VT switch (matches sway); every
other key goes to the lock client. The same non-VT shortcut gate applies while
an exclusive `overlay`-layer surface holds focus (e.g. a modal logout prompt),
so launchers and workspace switches cannot fire behind it. Drag-and-drop
starts (`request_start_drag`) are rejected unconditionally while locked,
cancelling any attached data source.

`session_locked` (survives a lock client crash) and `lock.active` (nulled
the moment that lock's `wl_resource` is gone, crash or not) are deliberately
two separate fields: per spec, a client dying without calling
`unlock_and_destroy` must not unlock the session, so `session_locked` is
only ever cleared by a real `unlock` event. The reject-a-second-lock check
in `handle_new_session_lock` tests `lock.active`, not `session_locked`, so a
replacement client can `lock()` and take over recovery after a crash — the
compositor-policy recovery path the spec names. Any client can do this
(no allowlist), so a crashed lockscreen plus a hostile local client could
unlock; the same holds in sway. An abandoned lock tints the rects red
(sway's polish) so a stuck-locked screen is distinguishable.

`wlr_session_lock_v1_send_locked()` is deferred until every enabled output
has committed a frame since the lock began; with no enabled output it's
sent at once (unlit outputs show nothing and come back covered).

- Restricted from sandboxed clients and Xwayland via `security-context-v1`
  global filtering (see "Security context & global filtering"). Unsandboxed
  clients can still bind it (no per-binary allowlist).

## Qt/GLib event loop bridge (`core/qt_glib_bridge.{h,cpp}`)

Qt runs on `QEventDispatcherGlib`, but Biome never calls `QApplication::exec()`.
The bridge drives `g_main_context_default()` from `wl_event_loop` instead, so
Qt/QtDBus (posted events, `deleteLater()`, D-Bus replies) dispatch fd-driven
with zero idle CPU. Replaced a 10ms polling pump (`8677ffb` has the full
research writeup).

- **`wl_display_run()` stays primary.** Flipping to `exec()` would lose
  wlroots' `wl_display_terminate()` (host hangup, DRM/libinput failure).
- **Re-query and resync fds every cycle.** Dispatch changes GLib's fd set;
  skipping the resync is how a D-Bus reply silently never dispatches.
- **Acquire once, never release.** Single-threaded and the context's sole
  driver for the process lifetime.
- **Livelock guard.** A source whose `prepare()` always reports ready would
  spin `rearm()` and starve the compositor (including the terminate check);
  it's capped at `kRearmLivelockGuard` iterations, then deferred via an idle
  source.
- Any future `GSource` on the default context is dispatched for free.

Closing a nested backend's host window doesn't terminate Biome: wlroots
handles `xdg_toplevel.close` with `wlr_output_destroy()`, not
`wl_display_terminate()`. Intended, not a bridge bug.

## Layer-shell reconfigure-storm bug (Workstream A)

Found on the first bare-metal multi-monitor test: cursor motion was jerky
system-wide whenever the desktop wallpaper (a full-screen layer-shell
surface) was enabled. Low CPU while visibly stuttering ruled out a
busy-loop; a `WAYLAND_DEBUG=1` capture showed every mapped layer-shell
surface cycling through configure/ack/commit on repeat, forever, with the
configured size identical every time.

Root cause, confirmed by reading wlroots' own
`wlr_layer_surface_v1_configure()`: it's unconditional — it always sends a
fresh configure regardless of whether the box changed, and leaves dedup
entirely up to the compositor. `handle_layer_surface_commit()` called
`arrange_layers()` on *every* commit from *any* layer surface on the
output, including a plain content-only repaint — so any surface committing
reconfigured every other layer surface, each of which acks and recommits
per normal client behavior, retriggering `arrange_layers()` again. A
self-sustaining storm, naturally paced by buffer-release/vsync timing
(which is why it stayed cheap on CPU while still starving pointer-motion
delivery every ~20–40ms).

Fixed by gating the commit handler's `arrange_layers()` call on the
surface's `committed` state actually containing a layout-relevant bit
(`DESIRED_SIZE`/`ANCHOR`/`EXCLUSIVE_ZONE`/`MARGIN`/`LAYER`) — a plain
content commit now leaves every other layer surface untouched. A narrow
safety net (`arrange_layers()` also called once at map time) covers the one
transition the now-gated commit handler can no longer be relied on to catch.

**Related, smaller finding on the way to this fix:** `exclusive_zone == -1`
(not `0`) is the documented idiom for "a wallpaper/lock-screen surface that
claims no space of its own but should still be sized against the *full*
output, not other layers' reserved space" — `wallpaperwidget.cpp` originally
used `0`, which sized it against the panel-shrunk `usable_area` instead,
leaving an uncovered strip behind the panel as well as contributing to the
reconfigure churn above.

## Keyboard-focus chokepoint (Workstream B)

A recurring bug class: several call sites granted keyboard focus directly
via `wlr_seat_keyboard_notify_enter()`, bypassing `focus_toplevel()`'s
bookkeeping entirely (the layer-shell keyboard-interactive grab, the
Xwayland unmanaged-surface grab, `xdg_popup` map/unmap, and the
"clicked a non-toplevel surface" cursor path) — each one independently
capable of leaving stale/duplicate focus state in `windowlist` and similar.
Rather than patch each site as found, all five were migrated onto one new
chokepoint, `grant_keyboard_focus_to_non_toplevel(BiomeServer*,
wlr_surface*)` (`desktop/toplevel.{h,cpp}`), which clears the previously
focused toplevel's state before granting focus to anything that isn't a
`BiomeToplevel`. `focus_toplevel()` itself still calls `notify_enter()`
directly, deliberately, so an active popup grab still wins over a
newly-mapped toplevel trying to steal focus. Worth remembering as a
pattern: any *new* code path that grants keyboard focus to something other
than a normal toplevel should go through this chokepoint, not call
`wlr_seat_keyboard_notify_enter()` directly.

Layer-shell `keyboard_interactivity` is enforced at the same two
chokepoints: while a mapped top/overlay `exclusive` surface exists
(`layer_shell_exclusive_focus()`), both refuse focus to any other client,
and `focus_topmost_on_active_workspace()` (every focus-restore path) hands
focus back to it. Only that surface takes focus on map; `on_demand` takes it
on click, `none` never.

`BiomeServer::activated_toplevel` tracks the one xdg-activated toplevel
(set in `set_toplevel_focused`, nulled on unmap). Clearing focus entirely goes
through `clear_keyboard_focus()`, never a bare
`wlr_seat_keyboard_notify_clear_focus()`, or the old window stays activated.

While locked, the chokepoint refuses everything but lock surfaces, and
`focus_topmost_on_active_workspace()` hands focus to a mapped lock surface
(`session_lock_refocus()`) instead. Lock start ends any seat grab first: an
`xdg_popup` grab's keyboard enter/clear_focus are no-ops, so it would
otherwise keep the keys.

## `GlobalShortcuts` portal architecture (Workstream C)

`org.freedesktop.portal.GlobalShortcuts` is a *frontend* interface that the
system's `xdg-desktop-portal` daemon brokers to a desktop-specific
*backend* implementing `org.freedesktop.impl.portal.GlobalShortcuts` (what
KWin/Mutter actually implement). Biome implements the backend, not the
frontend, per the Decoupling goal — this is what lets any portal-aware
client (not just Forest) use it. Backend methods
(`CreateSession`/`BindShortcuts`/`ListShortcuts`/`ConfigureShortcuts`) reply
synchronously, unlike the frontend's async `Request`-object protocol.

Broker wiring needs two git-tracked files installed to real
`xdg-desktop-portal` search paths: `data/xdg-desktop-portal/portals/biome.portal`
and `data/xdg-desktop-portal/biome-portals.conf`. `biome-portals.conf` routes
only `GlobalShortcuts` to `biome`, `ScreenCast`/`Screenshot` to `wlr`
(`xdg-desktop-portal-wlr`, over Biome's `ext-image-copy-capture-v1` and
`ext-foreign-toplevel-list-v1` globals — no in-Biome `ScreenCast` backend), and
`default` to `gtk`. Desktop shells ship their own `<shell>-portals.conf` (and
optional `xdg-desktop-portal-wlr` chooser config) rather than relying on `biome`
in `DesktopNames`. No `.service` D-Bus-activation file is shipped — Biome
self-registers at startup since it's the compositor and is always already
running by the time a portal call could make sense; a D-Bus-activation `Exec=`
here would risk launching a second `biome` process as a side effect of a stray
portal call.

D-Bus dispatch inside Biome rides on the Qt/GLib event loop bridge (see
that section); any future Qt/D-Bus `ipc/` module needs nothing extra.

### Shortcut triggers (`core/trigger.cpp`)

- Key names are lowercased at parse. A trigger matches if its keysym equals
  the lowercased translated keysym **or** the key's level-0 keysym, so
  `SHIFT+exclam` and `SHIFT+1` both fire, and Caps Lock doesn't break letters.
  Caps Lock/Mod3/Mod5/NUM are ignored when matching.
- Empty parts (`CTRL+`, `a++b`) are rejected.
- Bare-key policy: a keyed trigger needs a non-Shift modifier unless it is an
  F-key, `XF86*`, Print/Pause/Break/Sys_Req. Bare-modifier taps are allowed,
  first-come per modifier.
- A keyboard removed mid-hold fires `Deactivated` for its held bindings.
- **Non-Latin fallback:** when neither the translated nor level-0 keysym is
  ASCII (Cyrillic, Greek, ...), a trigger may also match the key's level-0
  keysym in the first other layout that has an ASCII one there, else the
  physical US-QWERTY keysym for the evdev code. Exact matches are tried over
  every binding first; Latin layouts (QWERTZ, AZERTY) never use the fallback.

## Alt-Tab switcher (`desktop/switcher.cpp`)

- The first Tab starts from the focused window (next/previous of it); with
  nothing focused it lands on the MRU (or LRU on Shift) window.
- The overlay appears only after 100 ms (`show_timer`), so a quick Alt+Tab
  tap switches without a flash. `Esc` while held cancels.
- Every key the switcher swallows is recorded in `BiomeKeys::held` with no
  release callback, so its release is swallowed even after the switcher closed.

## Swallowed keys and keyboard enter (`core/keybindings.cpp`)

A consumed press (Alt-Tab, built-in/portal shortcuts, window menu) stays
consumed for that physical key until it comes up: repeats and the release are
swallowed too, and `keys_for_enter()` leaves it out of
`wlr_seat_keyboard*_enter()`'s key list. Clients read that list as "still down"
and Xwayland replays it as presses, so a key still held across a focus change
(like Tab on a quick Alt+Tab) would otherwise stick down in the X11 window it
lands on.

## Outside resize borders (`desktop/decoration_bridge.cpp`)

A decorated, unmaximized frame gets a 6 px (`kOutsideResizeBorder`) invisible
grab ring: four 0-alpha `wlr_scene_rect`s under the strips. `wlr_scene` skips
0-alpha rects when rendering but still hit-tests them, so they cost nothing to
draw. `DecorationFrame::hitTest` takes negative / past-edge coordinates for them.

## Window shadows (`decoration/shadow.*`, `desktop/decoration_bridge.cpp`)

Floating server-decorated windows only; client-decorated ones draw their own.
The theme sets these on `#biomeFrame` (unitless logical pixels, limited to 64):

| Property | Meaning |
|---|---|
| `qproperty-shadowColor` | Color; its alpha is the opacity |
| `qproperty-shadowBlur` | Fade-out distance, like CSS's blur radius. 0 (default) = no shadow |
| `qproperty-shadowRadius` | Corner radius; at least the frame's largest, or corners show a gap |
| `qproperty-shadowOffsetX`, `qproperty-shadowOffsetY` | Shift right/down |

- Four corner images and four 1 px wide edges that `wlr_scene` stretches, so a
  resize redraws and uploads nothing. Windows share the rendered images.
- Nothing is drawn under the frame, where a translucent client would show it.
- `shadow_floating` keeps its old value while `reposition_pending`, so the
  shadow changes together with the frame.
- Qt never resets a `qproperty` whose rule stopped matching, so
  `DecorationFrame::repolish()` does.

## Shared lock keys (`core/input.cpp`)

Caps Lock and Num Lock are shared across physical keyboards: a change on one
is pushed to the others with `wlr_keyboard_notify_modifiers()`, which also
updates their LEDs (`syncing_locks` stops the re-entry). A new keyboard
starts with the shared state. Virtual keyboards own their keymap and state,
so they're left out.

## Workspace protocol (Workstream D)

`ext-workspace-v1` uses wlroots' `wlr_ext_workspace_v1` helper: one group
entered by every output, one handle per workspace with `id` `"<index>"`, name
`"<index + 1>"` and coordinates `[index]`; only `activate` is advertised.
**`org.biome.Workspaces` workspace numbers are the ext-workspace `id` parsed as
an integer** (Forest falls back to arrival order when no `id` came, i.e.
another compositor or an older Biome). It covers switching/listing but has **no toplevel↔workspace
linkage at all** (checked against both its own XML and
`wlr-foreign-toplevel-management-unstable-v1.xml`) — that's why the final
design is a hybrid: `ext-workspace-v1` for switching/listing/active-highlight,
plus a narrow `org.biome.Workspaces` DBus interface purely for the
toplevel↔workspace relationship windowlist's "move to desktop" and the
per-desktop dot counts need. Correlating a `wlr_foreign_toplevel_handle_v1`
object with the DBus interface's toplevel argument (no stable string
identity otherwise) is done by also adopting `ext-foreign-toplevel-list-v1`
purely for its auto-generated stable `identifier` string, and pairing the
two handles by creation-order arrival in `foreign_toplevel_create()` — the
same approach other wlr-ecosystem clients use for this exact gap.

## Gamma ramps (`core/gamma.cpp`)

`wlr_scene` owns `wlr-gamma-control` and applies ramps with frame commits. Two
things it doesn't cover:

- A new `wlr_scene_output` starts with no ramp, so `output_set_enabled()` calls
  `gamma_reapply()`.
- `wlr_scene_output_build_state()` consumes a pending ramp. A caller that
  doesn't commit the state (the fade snapshot) must commit the color transform
  itself.

## Live output management (`core/output.cpp`, `core/output_management.cpp`)

`wlr_output_manager_v1` handles `test`/`apply` for `wlr-randr`-style clients.

- **The last apply persists.** A successful `apply` (any client) writes each
  configured head's `[Outputs]` entry to the user `Biome.conf`, in the format
  `load_output_configs()` reads (explicit mode, shortest round-trip float
  scale, so a re-apply of the restored layout compares equal). `test`,
  hotplug repair and startup never write; unmentioned connectors keep their
  entries. Identity-based (make/model/serial) profiles are the shell's job.

- **One geometry path.** `output_sync_geometry()` (layout `change` signal) is
  the only place that positions per-output scene state (layer trees, lock
  tree/rect) and re-runs `arrange_layers`; an output out of the layout has
  its trees hidden, not moved. `output_set_enabled()` owns layout/scene-output
  membership and destroys the scene output before leaving the layout.
  A disabled output is out of `output_layout` entirely (it keeps a
  `current_mode`, so membership would give it hit-testable space).
- **Gap validation is compositor policy.** `wlr_cursor` clamps to the closest
  layout point, so a gap between outputs traps the cursor. `test` and `apply`
  both run `layout_is_connected()` on the *resulting* boxes (effective size =
  mode/scale, transform-swapped) and fail rather than auto-arrange; overlap is
  allowed for mirroring. Hotplug/unplug can't be rejected, so
  `output_relayout()` repairs instead: restore every output's last live
  position (`output_configs`), auto-place positions older than the latest
  apply (`position_generation`), then close gaps around the top-left output
  (`core/output_arrange.cpp`: drop empty bands, then attach leftover groups).
  The repair is never written back, so replug restores the last live layout.
- **`output_layout_settled()`** runs once after a change settles (not from the
  layout `change` signal, which fires per head mid-apply): window relocation,
  then the cursor (layer surfaces were already arranged from the `change`
  signal, so exclusive zones are current). Windows still overlapping an output keep absolute coordinates;
  only off-screen windows and their restore boxes are pulled to the nearest
  output, and maximized/fullscreen ones re-fit.
- **Disabling an output closes its layer surfaces** (protocol `closed`), same
  as unplug (`output_set_enabled` -> `layer_shell_close_output_surfaces`).
  Clients re-create them on the remaining screens.
- **DRM gotchas.** A disabled head has no mode, so clients send none and
  wlroots makes a 0x0 custom mode; we substitute the current/preferred mode.
  Batched `wlr_backend_test/commit` allocates no buffer, so enabling or
  re-moding needs a cleared one attached ("No primary frame buffer"). A
  modeset on a DPMS-off connector fails, so apply powers outputs on first.

## Accepted non-standard behavior

Deliberate deviations from protocol or common compositor practice that
Forest depends on. Open ones (bugs, spec gaps slated for removal) live in
`docs/roadmap.md`. Audited 2026-11-15.

- **`org.biome.Workspaces` D-Bus** for toplevel↔workspace linkage (see
  "Workspace protocol" above). Forest's windowlist/deskswitch check
  `isAvailable()` and degrade without it.
- **ext-foreign-toplevel-list ↔ wlr-foreign-toplevel paired by creation
  order.** Forest's windowlist relies on Biome creating both handles
  back-to-back (and on binding both globals in one dispatch); neither
  protocol guarantees it.
- **Bare-modifier triggers in the GlobalShortcuts backend.** A lone
  `LOGO` (etc.) fires on an uninterrupted tap; not in the shortcuts-spec
  grammar, so Forest's Meta menu hotkey won't bind on other backends.
- **`compositor-keybindings/biome.json`** describes the rebindable built-ins
  (see "Configurable built-ins"); no standard covers this. Forest hides that
  settings section without it.
- **Layer-shell fades keyed by namespace** (`[LayerShell]` config,
  `core/fade_config.h`). Compositor-side animation picked by client
  namespace; Hyprland's `layerrule` is the precedent. The shell's package
  supplies its namespaces via a conf.d drop-in (see "Config sources").
- **Every newly mapped toplevel takes focus**, with no xdg-activation token
  check. Common floating-WM convention (sway does the same); xdg-activation
  only governs raising already-mapped windows.
- **An honored xdg-activation token gives an `xdg_popup` keyboard focus**
  (see "xdg-activation"). Forest's hotkey-opened menus rely on it; elsewhere
  they open without keyboard focus.
- **Reconnected outputs get their last layout back** (`[Outputs]`, "Live
  output management"). Forest's displays service skips re-applying a
  profile when a monitor drops and returns within its debounce.
- **ext-workspace: one global group, no `output_enter`.** Workspaces are
  global, not per-output; per-output-filtering clients may show none.

## Idle inhibit visibility (`desktop/idle.cpp`)

An inhibitor counts only while its surface is visible on some enabled
output, on any monitor, focused or not. It's re-evaluated on every output
frame, since anything that shows or hides a surface damages an output.

- Visibility = an enabled scene buffer for that surface with a non-NULL
  `primary_output` (this covers occlusion and offscreen). Disabling an
  ancestor (minimize, workspace switch) clears the buffers below it in
  wlroots 0.19+; 0.18 left `active_outputs` stale, which is why this once
  needed a hand-rolled subtree skip.
- Disabled (DPMS/blanked) outputs don't count, so inhibitors drop while
  everything is dark; the next frame after wake restores them.
- Opaque lock surfaces occlude everything, so a locked session isn't held
  awake by a video behind the lock.

## Layer-shell fade warmup (`desktop/layer_shell.cpp`)

Fade-ins don't stamp their start time at map. Each one raises
`BiomeOutput::fade_warmup_ticks` (Opacity 1, ScanoutSnapshot 2) and renders
invisible until it runs out. Then every pending fade-in on that output starts
on the same tick.

- Why: the first flip after a scanout fade's new output-sized buffers takes
  ~65 ms (4K). A fade stamped at map loses that time, so forest-logout jumped
  to ~30% opacity before this.
- Shared per output, so forest-logout and its dim ramp in step.
- An unstarted fade has a zero `fade_start`. `elapsed_fraction()` returns 0 for
  it, so cancelling during warmup fades out from 0, not 1.

## Layer-shell fade config

Layer-shell surfaces fade in/out compositor-side (per-frame
`wlr_scene_buffer_set_opacity()`) for the namespaces in `Biome.conf`
`[LayerShell] fadingNamespaces=` (comma list; empty = none). Code:
`core/fade_config.*`, `desktop/layer_shell.cpp`.

- Why compositor-side: Wayland has no whole-surface alpha. `setWindowOpacity()`
  is a no-op under QtWayland, and client-side opacity animation of a full-screen
  surface stutters (full buffer recommit per frame). Cheap small widgets can
  still animate client-side.

## Decoration and scan-out notes

- Decoration state is cached on `BiomeToplevel`; re-rendering the window-sized
  QImage on every `xdg_toplevel_commit` blocked the single-threaded loop.
- wlroots DEBUG lines `Failed to get DMA-BUF from buffer` / `Failed to import
  buffer for scan-out` are expected: the CPU-rendered decoration/switcher buffer
  (`kDecorationBufferImpl`) has neither dmabuf nor shm, so direct scan-out falls
  back to compositing.

## Screencopy (`desktop/foreign_toplevel.cpp`)

wlroots implements `wlr-screencopy-unstable-v1` entirely; Biome only creates
the global.

- Withheld from sandboxed clients and Xwayland (see "Security context & global
  filtering"); unsandboxed host clients can still capture.
- Captures while locked show the lock screen: it copies what's presented.

## Image copy capture (`desktop/foreign_toplevel.cpp`)

`ext-image-copy-capture-v1` with output and foreign-toplevel sources (wlroots
implements both; Biome creates the globals). Same filtering policy as
screencopy.

- Each `BiomeForeignToplevel` owns a private always-enabled `wlr_scene` holding
  a second copy of the surface tree, and the capture source is built from that
  scene. Capturing `scene_tree` directly would render nothing for hidden
  (minimized/other-workspace) windows and would include windows stacked above.
- One source per toplevel, created on first request, freed with the scene.
- Frames are only sent on damage, so a static window yields one frame.
- Toplevel capture scenes are disabled and active capture sources are revoked
  (`foreign_toplevel_set_capture_blank`) when entering lock, and new
  per-toplevel capture requests receive an inert source while locked so clients
  cannot hold a live capture handle across a lock cycle.

## Data control (`core/main.cpp`)

wlroots implements both `ext-data-control-v1` (standard replacement) and
`wlr-data-control-unstable-v1` (kept for legacy clients like `wl-clipboard`)
entirely; Biome only creates both globals. Both route sets through
`wlr_seat_request_set_selection`/`wlr_seat_request_set_primary_selection` with
a null seat client (skipping serial-origin validation), which `core/input.cpp`
accepts unconditionally.

- Withheld from sandboxed clients and Xwayland (see "Security context & global
  filtering"); unsandboxed clipboard managers can still read/set both
  selections, including while locked.
- Xwayland picks up data-control sets through the normal seat selection path.

## Virtual input (`core/input.cpp`)

`zwp_virtual_keyboard_manager_v1` and `zwlr_virtual_pointer_manager_v1` feed
the same keyboard/cursor pipelines as physical devices (shortcuts, idle
activity, pointer constraints, session-lock focus all apply uniformly).

- Withheld from sandboxed clients and Xwayland (see "Security context & global
  filtering"); unsandboxed OSKs/remote-desktop tools can still inject input
  (including into the lock screen).
- Virtual keyboards supply their own keymap; creation doesn't replace an
  already-active seat keyboard (avoids broadcasting `NO_KEYMAP`), and
  destroying the active keyboard restores a remaining one (preferring a
  physical keyboard) so short-lived tools like `wtype` don't leave clients on a
  stale keymap or a null seat keyboard. `focus_toplevel()` records seat focus
  even with no keyboard attached, so a window mapped on a keyboardless session
  receives input once a virtual keyboard connects.
- Virtual pointers honoring `suggested_output` track `output->events.destroy`
  to clear `wlr_cursor_map_input_to_output()`, which wlroots does not clear
  itself.

## Input methods (`core/text_input.cpp`)

Relays `text-input-v3` (apps) to `input-method-v2` (IBus, Fcitx, on-screen
keyboards). v2 rather than v1 because wlroots implements it and IBus and Fcitx
both speak it. One IM per seat; a second gets `unavailable`.

- Text inputs get `enter` only while an IM is running.
- **Keyboard grab:** Biome's own shortcuts see a key first; the rest goes to the
  grab only while a text field is active. A release follows its press, except
  after a focus change, where held keys belong to the newly entered client.
- **Keys the IM passes back** come from its own virtual keyboard and go straight
  to the client, skipping shortcuts and modifier taps (already handled once).
  That copy lags the real keyboard, so focus changes and Super+drag read held
  keys from `text_input_source_keyboard()`.
- **Locked:** the IM is cut off, so a broken one can't block the password.
  On-screen keyboards can still type there through `virtual-keyboard`.
- **Popups** live at the bottom of `layers.osd`, placed under the cursor
  rectangle, or above it when there's more room. Clicking one never moves focus.
- Clients may skip `disable` on leave; wlroots then reports the next `enable` as
  a plain commit, so activation is checked on every commit.

## Security context & global filtering (`core/security.cpp`, `core/peer_sandbox.cpp`)

`security_init()` installs `wl_display_set_global_filter()` before any Wayland
global is created and advertises `wp_security_context_manager_v1` (via
`wlr_security_context_manager_v1`).

- **Deny-list:** 19 privileged globals (capture, toplevel/workspace management,
  data-control, virtual input, input methods, output/power/gamma, layer-shell, session-lock,
  idle-notify, and `wp_security_context_manager_v1` itself) are withheld from
  sandboxed clients and from Xwayland. `xwayland_shell_v1` is exposed only to
  Xwayland's own `wl_client`.
- **Classification order:** Xwayland is checked first by comparing against
  `xwayland->server->client` (its `socketpair` carries Biome's own PID). For
  other clients, `wlr_security_context_manager_v1_lookup_client()` catches
  Flatpak 1.15+ and any `security-context-v1` sandbox; otherwise a fail-closed
  fallback verifies `SO_PEERPIDFD` against `wl_client_get_credentials()` PID,
  inspects `/proc/<pid>` for `/.flatpak-info`, AppArmor `snap.*` labels, or
  `/meta/snap.yaml` inside a non-host root (`O_NOFOLLOW | O_NONBLOCK`), and
  re-checks `poll(pidfd, 0) == 0` after reading to prevent PID-reuse races.
  Any inspection error (non-dumpable peer, unmapped PID namespace, exited peer,
  missing `SO_PEERPIDFD`) fails closed.
- **Per-client cache & `PR_SET_DUMPABLE` invariant:** fallback classification
  is cached on each `wl_client` via `wl_client_add_destroy_listener()` so
  subsequent filter callbacks do zero syscalls. Trusted clients that drop
  `PR_SET_DUMPABLE` (e.g. `forest-lockscreen`) must call `prctl(PR_SET_DUMPABLE,
  0)` *after* their initial Wayland registry roundtrip so the cached trust is
  already recorded before `/proc/<pid>/root` becomes unreadable.

## xdg-activation (`desktop/xdg_activation.cpp`)

Only path for a client to raise an already-open window (single-instance
relaunch, link/notification/tray click). New windows don't need it: map-time
focus is unconditional.

A token is honored iff all of:

- wlroots accepted it (serial sent to the requester; source surface focused
  *at issue*) **and** it has a seat + serial — seat-less tokens skip
  wlroots' checks entirely. Exception: tokens Biome issues itself
  (`xdg_activation_issue_token()`, the GlobalShortcuts `activation_token`),
  minted after the hotkey's press is noted so it doesn't count against them;
- the requester got the most recent button/key press when it was issued, and
  no press has gone to a different client since (`press_recipient_changes`).
  Input-based, not focus-based: a menu closing after the click moves focus
  without invalidating the token. Presses on Biome's decoration count as the
  window's client; compositor-consumed keys and clicks on nothing count as
  "different";
- the session isn't locked; the target is a mapped xdg toplevel, or a popup.

Honored → `activate_toplevel()` (same as a taskbar click; no fullscreen
exception). Otherwise → `set_toplevel_urgent()`: `urgent` QSS property on
`#biomeFrame` and switcher icons, plus `ext-workspace-v1` `urgent` on the
window's workspace; cleared on focus. Token lifetime is wlroots' 30 s.
Because wlroots silently drops `xdg_activation_v1.activate` without emitting
`request_activate` when a token is unknown, expired, already used, or was
rejected at commit time, `xdg_activation.cpp` also registers a
`wl_display_add_protocol_logger()` hook that runs before wlroots' handler:
when `wlr_xdg_activation_v1_find_token()` misses, it marks a mapped target
xdg toplevel urgent directly (known tokens fall through to
`request_activate`).

A popup has no raise or urgency: an honored token gives it keyboard focus
(on map if not yet mapped), otherwise nothing. This is how a non-grabbing
popup opened by a hotkey (no press serial to grab with) gets keys; other
popups take focus on map only if they grab.

Xwayland has no tokens: `_NET_ACTIVE_WINDOW` sets urgent, `WM_HINTS`
urgency sets/clears it; neither focuses.

Launchers must mint the token in the click handler, before hiding the menu
(the issue-time focus check needs the menu surface still focused). A tray
host passes one via SNI `ProvideXdgActivationToken` before `Activate`.
Relaunching an app from a terminal (no `XDG_ACTIVATION_TOKEN`, or an
expired/rejected token) only marks it urgent — intended.

## Touch (`core/touch.cpp`, `core/touch_map.cpp`)

A touch-down goes natively (`wl_touch`) to the surface under it if that surface's
client binds touch and no compositor UI or grab owns input; otherwise one point at
a time emulates a left-button pointer (sway's model), which covers decorations,
the window menu and touch-less clients. A client move/resize request follows a
touch point down on that window in preference to the pointer.

No input config, so each touchscreen's output is worked out (`touch_pick_output`):
libinput's output name, else an earlier tap-to-identify answer, else the output
with matching physical size (EDID mm), else the sole built-in panel, else the
sole output. It is redone on every layout change, since wlroots keeps a stale
mapping when its output goes. The output's transform is applied to the
coordinates by hand.

When that leaves it unclear among several outputs (cheap USB panels often report
no size, and generic EDIDs carry no name), Biome asks: every output shows a scrim
and a target at its own slot, and since touch coordinates are panel-relative, the
tap's position says which output's target was hit. All of that device's touches go
to the prompt until then; Esc or a pointer press skips it for the session (whole
layout). Answers go to `$XDG_STATE_HOME/biome/touch.conf` (state, not config),
keyed by device name and matched by EDID serial, or connector + make/model
without one. Chosen over a Forest settings control to keep touch mapping out of
the Forest/Biome interface.

## Tablets and pens (`core/tablet.cpp`)

Same split as touch: a tool goes natively (`tablet-v2`) to the surface under it if
its client binds the protocol and no compositor UI or grab owns input; otherwise
it drives the pointer (tip = left, lower/upper barrel button = right/middle).
Whichever got the first press keeps the tool until everything is released.

- **Mapping:** a display tablet (libinput offers it calibration) is matched to an
  output by `touch_pick_output`, without tap-to-identify. An opaque one spans the
  layout and stays unmapped, since `wlr_cursor` rotates a mapped tablet's input
  with its output.
- **Pads** pair with a tablet by libinput device group and follow keyboard focus.
- **Popups:** wlroots' `xdg_popup` grab ignores tablet tools, so a native press on
  another client ends it explicitly.
- **Lock** lifts every tool; the rest of a stroke in progress is dropped.
- **Not supported:** drag-and-drop started by a native tool (wlroots has no tablet
  drag), pad mode-switch feedback, and any user configuration.
- **Testing:** `integration.tablet` fakes the devices in the shim. For the real
  libinput path without hardware, create a pen with `uinput` in a VM (never the
  host session). X11 Krita ignores pressure from a pen plugged in after it started.

## Touchpad configuration (`core/touchpad_config.{h,cpp}`, `core/input.cpp`)

Physical pointer devices are tracked in `BiomeInput::pointers` and configured
through libinput when `wlr_input_device_is_libinput()` is true and
`libinput_device_config_tap_get_finger_count(dev) > 0` (touchpads only; mice
and virtual pointers are left untouched).

- **Defaults:** tap-to-click (`tap=true`, `tap_button_map=lrm`), tap-and-drag
  (`tap_and_drag=true`, `tap_drag_lock=disabled`), clickfinger
  (`click_method=clickfinger`, 1/2/3-finger click = L/R/M following
  `tap_button_map`), two-finger natural scrolling (`scroll_method=two_finger`,
  `natural_scroll=true`), disable-while-typing (`disable_while_typing=true`),
  `middle_emulation=false`, `left_handed=false`, `accel_speed=0.0`,
  `accel_profile=adaptive`, `send_events=enabled`.
- **Capability checks:** each setting checks device support bitmasks /
  availability (`click_get_methods`, `scroll_get_methods`, `dwt_is_available`,
  etc.) before applying, so dedicated-button or single-touch hardware falls back
  quietly without spurious errors.
- **Live reload:** `[Touchpad]` in `~/.config/Biome/Biome.conf` (and system
  drop-ins at startup) is reloaded live via `theme_watcher.cpp`'s existing
  `Biome.conf` `PathWatcher` calling `input_reload_touchpad_config()`.

## Pointer constraints (`core/pointer_constraints.cpp`)

A lock/confine is active only while its surface's root has keyboard focus
(sway's model; `seat->keyboard_state.events.focus_change` is the single
hook). Every way out of a game — Alt+Tab, the launcher hotkey, session lock,
closing the window — already moves focus, so there's no dedicated
"release pointer" chord. Root matching lets a client constrain a subsurface
(Firefox's content) while focus sits on the toplevel.

- On activation (and region change) the cursor warps into the region if
  outside it; the region stays empty until the surface's first commit after
  the request, so confinement also re-warps lazily from the motion path.
- Clamping only applies while the constrained surface has pointer focus and
  no Biome move/resize grab is running.
- Relative motion is always sent unclamped. Absolute motion (nested
  backends) is converted to a delta so both protocols work nested.
- On unlock, a locked pointer's `cursor_hint` is honored.
- Xwayland translates X11 grabs (Wine, SDL) into these same protocols; no
  X-specific handling.

## External decoration themes (`decoration/theme.cpp`, `ipc/theme_watcher.cpp`)

Config `[Theme] dir=` + `name=` selects a layered theme: `<dir>/<name>/theme.conf`
(`[General] parent_themes`, comma list), then `<dir>/<layer>/biome.css` and
`shared.css` concatenated for parents + the theme itself. Parsing (layer chain,
`[Palette]` -> `QPalette`, CSS concatenation) is the header-only `forest-theme`
library, built from the Forest repo and shared with `fstyleloader` (build
dependency `forest-theme-devel`, no runtime dependency). Layers without
`biome.css` are skipped; no usable layer, or keys unset → compiled-in
`builtin.qss`. An external theme replaces the built-in one, it isn't layered
over it.

The theme's `[Palette]` is applied to the app palette (with optional `[Theme] accent=` overriding `highlight`), and `theme.cpp` prepends
palette-derived QSS defaults (currently the snap/Alt-Tab highlight, from
`highlight`) that a layer's `biome.css` can override. The built-in theme keeps
Qt's default palette and its own hardcoded highlight. Optional `[Theme] scale=`
(default `1.0`) and `text_scale=` (absent = follow `scale`), clamped to
`foresttheme::kMinUiScale..kMaxUiScale` (`0.75..2.5`), are passed to
`foresttheme::stylesheet()` (and `scaleStylesheet()` for `builtin.qss`) so
decorations, window menus, and the Alt-Tab switcher follow the shell's global UI
size.

Live reload: `theme_watcher` (`ipc/theme_watcher.cpp`) does the initial
decoration-theme and icon-theme load, then watches `~/.config/Biome/Biome.conf`
via the shared debounced `watch_path()` helper (`ipc/path_watcher.cpp`, which
watches the file plus its nearest existing ancestor directory and re-arms on
every event so missing dirs and atomic renames work). On a `Theme/*` change it
re-reads `load_biome_config()` and calls `reload_decoration_theme()`: restyle,
clear `QPixmapCache`, re-layout every frame, keep each window's content origin
fixed, re-render, then `toplevels_relocate_for_layout` to re-fit
maximized/fullscreen windows. Drop-in (`/etc`) changes aren't watched.

### Platform theme, icons and fonts (`ipc/theme_watcher.cpp`, `desktop/app_icon.cpp`)

Biome's offscreen `QApplication` inherits `QT_QPA_PLATFORMTHEME` from the
session (e.g. Forest's `forest` platform-theme plugin), so system fonts and
icon themes come through standard Qt `QPlatformTheme` without hardcoding any
shell's config.

- **Icon theme:** if the active `QPlatformTheme` already supplies an installed
  `QIcon::themeName()`, Biome leaves it alone (calling `QIcon::setThemeName()`
  would set Qt's user override and block `QIconLoader::updateSystemTheme()`).
  Otherwise (standalone/bare-TTY without a platform theme) Biome sets XDG icon
  search paths and falls back to `$XDG_CONFIG_HOME/gtk-3.0/settings.ini`
  (`Settings/gtk-icon-theme-name`), then `hicolor`, and watches `settings.ini`
  with `watch_path()`.
- **Live updates:** an event filter on `qApp` handles `QEvent::ThemeChange`
  from the platform theme. An icon-theme change clears the app-icon raster
  cache and `QPixmapCache` and re-resolves every mapped window's icon; a
  `QApplication::font()` change runs `reload_decoration_theme()`.
- **App-icon ownership & hardening:** `app_icon.cpp` caches `.desktop` rasters
  in `std::shared_ptr<const IconImage>` handed out without copying pixels;
  `xdg_toplevel.set_app_id`, `wlr_xwayland_surface.set_class` and `set_icon`
  re-resolve live. `app_id` and non-absolute `Icon=` names containing `/`, `\`,
  `..`, or NUL are rejected; `.desktop`, icon, and fallback GTK settings files
  are opened with `O_NONBLOCK | O_CLOEXEC` and verified `S_ISREG` before
  reading (blocking FIFO/device-node wedges) with bounded file-size (1 MiB
  `.desktop`, 8 MiB icon) and decoded-dimension (4096×4096, including X11
  `_NET_WM_ICON`) caps.

## Cursor theme contract (`core/cursor_config.cpp`, `ipc/cursor_theme_watcher.cpp`)

`~/.icons/default/index.theme` (`[Icon Theme] Inherits=` and `Size=`, the
latter a Forest/Biome convention) is authoritative and preferred at startup
over `XCURSOR_THEME`/`XCURSOR_SIZE`; each env var is only used when its field
is absent (default size 24). `cursor_theme_watcher_init()` does the initial
load and watches `index.theme` via `watch_path()`. Reloading swaps
`server->cursor_mgr`, re-applies the active compositor cursor and refreshes
Xwayland's default cursor (`xwayland_set_cursor()`) before destroying the old
manager. Only a named cursor holds the manager: a client surface or hidden
pointer is left as is. Xwayland also gets `Xcursor.theme`/`Xcursor.size`
*appended* to the root's `RESOURCE_MANAGER` (at ready and on change; Xrm takes
the last value, and xrdb-set lines survive) for libXcursor clients.

## Xwayland xwm-connection reads (`desktop/xwayland_shell.cpp`)

- **Queue wake.** Any read on wlroots' xwm connection outside its event
  handler (Biome's own replies, or the one inside `xcb_flush`) can pull X
  events into xcb's queue, which wlroots only drains when the fd turns
  readable again. `xwayland_wake()` replaces the empty root property
  `_BIOME_WAKE` (root selects PropertyChange) to force that. Called after
  ready, xwayland-shell `new_surface` (surface pairing), the blocking
  `_NET_WM_ICON` read, and async reply polls.
- **No blocking reads after ready**, besides the icon lookup: Xwayland may be
  waiting on us. Per-window reads are issued async and polled
  (`xcb_poll_for_reply`) at map and from `reply_timer`.
- **Pre-map `_NET_WM_STATE`.** wlroots reads it only at associate, after
  MapNotify already made it overwrite the client's value, so start-fullscreen
  /maximized is read at `map_request` (queued ahead of that write) and applied
  at map. Maximized needs both axes, matching `request_maximize`.
- **Wine `_WINE_HWND_STYLE`.** Some games leave fullscreen by switching
  `WS_POPUP` to a captioned style with no EWMH request. Via
  `user_event_handler` (returns false, so wlroots still handles the event),
  only a popup→decorated transition while fullscreen exits it; the reverse
  restores fullscreen only if Biome did that exit. The first value read is
  just a baseline.

### Window menu (`decoration/menu.cpp`, `desktop/window_menu.cpp`)

A real `QMenu` rendered offscreen like the switcher (transparent `MenuRoot`
parent, `Qt::Widget` flags, hover via `setActiveAction`); the compositor does
all input. Its QSS comes from each theme layer's `shared.css`, the same file
Forest's `fstyleloader` appends to every app's stylesheet, so menu styling is
defined once (anything else both should style identically goes there too). `theme.cpp` loads `shared.css` after the `biome.css` layers; an
external theme without one gets unstyled menus. `builtin.qss` carries a copy.

- Modal: while open, `cursor.cpp` and `input.cpp` consume pointer/keyboard
  input before anything else. A release activates only after a press landed
  inside the menu, so the opening click's release can't trigger an item; that
  release is still forwarded to the seat if the seat saw the press.
- Move/Resize from the menu warp the cursor onto the titlebar / bottom-right
  corner and set `grab_from_menu`: no button is held, so the next press ends
  the grab.
- `layers.above` holds always-on-top windows (`toplevel_layer()`); fullscreen
  still wins while set.
- Closed on workspace switch, session lock and target unmap/move.
- xdg `show_window_menu` is honored only from the pointer-focused client
  (`WINDOW_MENU` is advertised). Xwayland has no equivalent request.

### Selector contract (renaming any of these breaks shell themes)

| Selector | Widget |
|---|---|
| `biome_decoration--DecorationFrame#biomeFrame` | Whole frame; props `focused`, `urgent`, `biomeMaximized`; `qproperty-shadow*` (see Window shadows) |
| `QWidget#biomeTitlebar` | Titlebar |
| `QLabel#biomeTitle` | Title text |
| `QToolButton#biomeTitleIcon` | App icon |
| `biome_decoration--DecorationBorder`, `#biomeBorderLeft/Right/Bottom` | Borders |
| `biome_decoration--DecorationButton#biomeButtonMinimize/Maximize/Close` | Buttons (`qproperty-icon`, `:hover`, `:pressed`) |
| `#biomeContent` | Client-area spacer |
| `QWidget#biomeSwitcherRoot`, `QFrame#biomeSwitcherPanel` | Switcher |
| `QToolButton#biomeSwitcherIcon` | Switcher entry; props `selected`, `urgent` |
| `QLabel#biomeSwitcherTitleLabel` | Switcher title |
| `QWidget#biomeMenuRoot`, `QMenu#biomeMenu` | Window menu (styled by plain `QMenu` rules in `shared.css`) |
| `QWidget#biomeSwitcherHighlightRoot`, `QFrame#biomeSwitcherHighlight` | Switcher highlight |

Icon `url()`s must be absolute paths (Qt resolves relative ones against the
process cwd). Built-in `:/biome/decoration/icons/*.svg` are dark-coloured.

## Pixel-exact windows (`core/pixel_align.*`, `core/pixel_crop.*`)

`wlr_scene` rounds both edges of a box while clients round only its length, so
at fractional scales a quarter of offsets per axis draw a buffer one pixel off
its size, resampling (blurring) it. For client windows, two fixes by direction:

- **Buffer a pixel too big** (the only case at 1.5 and 2.5): `PixelExactCrop`
  cuts off its last row/column while the scene renders. Covers every client
  surface drawn at the output's scale, on each output, mid-drag too. It writes
  `src_box` directly and restores it after: `wlr_scene_buffer_set_source_box()`
  would damage the whole window on every commit.
- **Buffer a pixel too small** (about 6% per axis at 1.25 and 1.75): geometry
  has to change. Floating xdg windows are nudged by 1 on commit, grab end and
  layout changes. Maximized and snapped ones grow by 1 under their titlebar or
  the panel; shrinking them instead showed the wallpaper through the gap.

Scales that aren't multiples of 0.25 are best effort. X11 windows are drawn at
1x and scaled anyway.

Decoration strips need no geometry changes, since Biome picks their buffer size:
`strip_pixels()` rounds up, and `PixelExactCrop` cuts the spare pixel when the
box is drawn smaller. It always cuts a strip's inner end, as the outer one has
the outline (often a single pixel) and rounded corners. The titlebar and bottom
border have two outer ends, hence their split into left and right strips where
the window buttons start.

Overlays stay put, so they need no cropping. `osd_align()` moves menus, the
switcher panel and touch prompts by up to a pixel to where nothing is resampled.
The switcher highlight and snap preview have to match a box, so
`osd_outline_show()` draws them at the exact size they get on screen instead.

`integration.fractional-sharpness` checks this with a noise-filled window; a
smooth pattern would hide most of the resampling. Frames, the switcher and
the window menu are checked with a flat-coloured theme, where any blended colour means resampling.

## Testing & fuzzing (`tests/`, `tests/fuzz/`)

- **Headless integration suite (`tests/integration/`):** runs under
  `dbus-run-session` with `WLR_BACKENDS=headless WLR_RENDERER=pixman` in both
  local `ctest` and `biome.spec` `%check` (`BIOME_INTEGRATION_TESTS=ON`).
  `session-bus.conf` has no service directories, so tests can't activate the
  host's D-Bus services.
  `GlobalShortcuts` is exercised by `biome_portal_test` over GLib/GDBus
  (matching `xdg-desktop-portal`'s wire layer) rather than QtDBus, covering
  signatures, optional `description`, bind policy, collisions, `Session.Close`,
  caller disconnect cleanup, and live `Activated`/`Deactivated` delivery.
- **Deterministic replayable fuzz targets (`tests/fuzz/`):** `trigger`,
  `app_icon`, and `output_config` each implement `LLVMFuzzerTestOneInput()`
  with invariant traps. Normal builds link them against `replay.c` (sorted
  corpus files + fixed-seed pseudo-random inputs) so `ctest` runs them with
  GCC or Clang; `-DBIOME_BUILD_FUZZERS=ON` (Clang) builds real
  `libFuzzer` + ASan/UBSan binaries.
- **Linker hardening:** `CMakeLists.txt` enables `LINKER:-z,relro,-z,now` and
  `CMAKE_EXPORT_COMPILE_COMMANDS=ON` so local builds match distro full-RELRO /
  immediate-binding semantics.

## Compositor crash recovery (`core/supervisor.{h,cpp}`, `core/lock_state.{h,cpp}`)

`biome --supervise [-s <cmd>]` enters a Qt-free, wlroots-free supervisor early
in `main()` that keeps the Wayland listening socket alive across compositor
crashes while keeping Biome decoupled from any shell's session manager or
locker.

- **Identity & signal loop:** renames `/proc/<pid>/comm` to `biome-supervise`
  (`PR_SET_NAME`) so `pkill -x biome` targets only the compositor child, and
  enables `PR_SET_CHILD_SUBREAPER`. Blocks `SIGTERM`/`SIGINT`/`SIGHUP`/`SIGCHLD`
  with no-op handlers (never `SIG_IGN`) and drives supervision with
  `sigtimedwait()` (plus `ppoll()` during the brief startup readiness pipe
  handshake); forked children restore default signal dispositions and masks.
- **Socket & fd handoff:** opens and verifies a private (`0700`, UID-owned,
  `O_NOFOLLOW`) `XDG_RUNTIME_DIR` fd, acquires `wayland-N.lock` (`flock`),
  unlinks only a UID-owned stale socket, binds via
  `/proc/self/fd/<runtime_fd>/wayland-N`, and listens. Each compositor child
  receives only `--socket-fd`, `--display-name`, `--lock-state-fd`, and
  `--ready-fd` (all immediately clamped `FD_CLOEXEC` in the child; `runtime_fd`
  and `lock_fd` never cross `execv`) and calls `wl_display_add_socket_fd()`.
  Socket and lockfile are unlinked while holding `lock_fd` on session end.
- **Fail-closed lock state:** supervisor allocates a single pre-faulted
  (`pwrite`) sealed `memfd` (`F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL`). The
  child verifies regular file, exact page size, required seals, and writable
  state, `mmap(MAP_SHARED)`s it, and immediately `close()`s the fd.
  `session_lock.cpp` atomically stores `1u` on lock acceptance and `0u` on real
  unlock (never on abnormal lock-client death). On restart, a non-zero page
  calls `session_lock_restore_locked()` before `wl_display_add_socket_fd()` and
  `wlr_backend_start()`, engaging opaque black `lock_rect`s (`lock.abandoned =
  false`, `lock.active = nullptr`) so outputs are born covered until a locker
  reclaims `ext-session-lock-v1`.
- **Sibling `-s` & `QT_WAYLAND_RECONNECT`:** `-s <cmd>` launches once after the
  first compositor signals readiness (`READY [<DISPLAY>]\n`), inheriting
  `WAYLAND_DISPLAY`, `QT_WAYLAND_RECONNECT=1`, and Xwayland `DISPLAY` if any; it
  stays alive across compositor restarts, and exiting `-s` terminates Biome and
  ends the session with `-s`'s status. Direct/unsupervised `biome` explicitly
  unsets `QT_WAYLAND_RECONNECT`.
- **Limits, fatal exits & orphan reaping:** 3 crashes within 60 s end the
  session (`exit 1`); non-restartable child failures (`kBiomeExitFatal = 78`:
  invalid handoff args, lock-state verification failure, backend/renderer/
  allocator/socket init failure) end immediately without restarting. Session
  teardown scans `/proc` with raw `SYS_getdents64` + `openat`/`read` (zero heap
  allocation) and runs `SIGTERM` → 2 s grace → `SIGKILL` on remaining
  descendants.
- **Post-crash incident marker:** before restarting Biome, supervisor atomically
  writes `0600` `$XDG_RUNTIME_DIR/biome-crash-incident` (key=value lines:
  `timestamp`, `epoch`, `display`, `supervisor_pid`, `signal`, `exit_status`,
  `count`), coalescing `count` while an unclaimed marker from the same
  `supervisor_pid` still exists so a shell can claim it via atomic rename after
  unlock.

## Frame pacing & commit fence gating (`core/frame_clock.{h,cpp}`, `core/output.cpp`, `core/commit_fence.{h,cpp}`)

- **Per-output late-latching (`FrameClock`, `timerfd`):** each `BiomeOutput`
  anchors its vblank grid from `wlr_output->events.present` and arms a
  `CLOCK_MONOTONIC` `TFD_TIMER_ABSTIME` `timerfd` (with `PR_SET_TIMERSLACK=1`
  set after forking `-s`) to wake at `next_vblank - (worst_cost + margin)`
  instead of committing immediately on `events.frame`. Intermediate damage while
  the timer is armed is coalesced.
- **Cost & adaptive margin:** frame cost is a rolling 1 s worst case (10 × 100 ms
  buckets) of both CPU commit wall time and `wlr_scene_timer_get_duration_ns()`.
  `wlr_scene_timer` is read at `events.present` when `WLR_OUTPUT_PRESENT_HW_COMPLETION`
  is set (DRM), or deferred to the start of the next frame commit on backends
  whose `present` fires before GPU completion (headless), and finished across all
  outputs before destroying the old renderer in `core/renderer.cpp`. Missed
  vblanks widen the safety margin and clean hits decay it; consistent lateness
  despite pre-vblank headroom learns fixed multi-vblank host latency (nested
  backends) rather than inflating the margin forever.
- **Bypass & damage discipline:** late-latching is bypassed when tearing
  (`tearing_page_flip`), VRR (`WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED`), or a pending
  session-lock frame is active, or when the refresh rate / vblank phase is
  unknown or stale (> 5 s idle). Commits check `wlr_scene_output_needs_frame()`
  first so idle outputs never submit blocking bufferless commits on mixed-Hz
  setups. Layer-shell fades (`desktop/layer_shell.cpp`) sample against the
  predicted presentation timestamp. Output disable and DPMS power-off disarm
  the timer and reset pacing state.
- **Slow-app commit fence gating (`core/commit_fence.{h,cpp}`):** when explicit
  sync (`wlr_linux_drm_syncobj_manager_v1`) is active, Biome hooks
  `compositor->events.new_surface` → `surface->events.client_commit` and locates
  the surface's pending syncobj state via the parallel public
  `wlr_surface_state::synced` arrays (matching the pointer returned by
  `wlr_linux_drm_syncobj_v1_get_surface_state()`, without touching `WLR_PRIVATE`).
  Unsignaled acquire timelines (checked with `DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT`)
  are held with `wlr_surface_lock_pending()` and a `wlr_drm_syncobj_timeline_waiter`
  (`flags = 0`, waiting for materialization and signal) capped at 32 waiters per
  surface. Signaling unlocks via `wlr_surface_unlock_cached()`; surface destroy
  cancels waiters without unlocking a tearing-down surface.

## Variable Refresh Rate / adaptive sync (`core/output.cpp`, `core/output_management.cpp`, `core/output_config.cpp`)

- **Auto-VRR policy:** on VRR-capable outputs (`wlr_output->adaptive_sync_supported`),
  Biome enables adaptive sync automatically whenever a visible fullscreen toplevel
  (in `layers.fullscreen`, enabled, `!reposition_pending`, not session-locked) sits on
  that output, and disables it once none remains. Fixed-status backends (nested Wayland/X11,
  headless, non-VRR DRM) have `adaptive_sync_supported == false` and are never toggled.
- **Test ordering & failure caching:** VRR transitions piggyback on real scene commits
  and are tested with `wlr_output_test_state()` before `tearing_page_flip` (DRM atomic
  rejects async page-flips on the same commit as a CRTC property change, so tearing yields
  only on the transition frame). A rejected enable sets `BiomeOutput::adaptive_sync_failed`
  so unsupported modes aren't re-tested every frame; the cache clears on mode/output-management
  changes and output re-enable.
- **Persistence & `wlr-output-management-v1`:** `OutputConfig::adaptive_sync` (default
  `false`, persisted in `[Outputs]` of `Biome.conf`) tracks explicit `wlr-output-management-v1`
  enable requests (`true` = always-on VRR, `false` = default fullscreen auto-VRR). On startup,
  a rejected configured `adaptive_sync=true` retries the same mode without VRR and caches the
  failure rather than disabling the output. `publish_configuration()` reports the logical
  `adaptive_sync_requested` state on VRR-capable outputs so fullscreen auto-VRR neither churns
  display-profile clients nor gets mis-persisted as always-on during unrelated applies.

## Automatic EDID-DPI default scaling (`core/output_scale.{h,cpp}`, `core/output.cpp`, `core/output_config.cpp`)

- **Unconfigured-only default:** `OutputConfig::scale` is `std::optional<double>`
  (`std::nullopt` when the connector or its `scale` key is omitted, or set to `auto`).
  On `server_new_output()`, an unset scale calls `default_output_scale()` using the
  chosen mode's pixel resolution (and recomputes if a rejected modeset falls back to the
  preferred mode). Startup never writes `Biome.conf`; any subsequent
  `wlr-output-management-v1` apply persists the applied scale, overriding auto-scaling
  on later connects and restarts.
- **DPI formula & bounds:** targets `96.0` DPI for external outputs and `125.0` DPI
  (closer viewing distance) for internal panels (`eDP*`, `LVDS*`, `DSI*`), snaps to 25% steps in
  `[1.0, 3.0]`, keeps raw scales `< 1.20` at `1.0` (so standard ~109 DPI 27" 1440p and
  34" ultrawide monitors stay unscaled), and caps the step so the logical short axis
  never drops below 720 px.
- **EDID sanity guards:** returns `1.0` when pixel or physical dimensions are missing,
  when EDID physical mm matches known aspect-ratio sentinels (`16×9`, `16×10`, `160×90`,
  `160×100`, `1600×900`, `1600×1000`), when the diagonal falls outside `[5", 30"]`
  (internal) / `[10", 65"]` (external), or when orientation-independent pixel vs.
  physical aspect ratio differs by more than 15%.

## Multi-column snapping (`desktop/snap_layout.{h,cpp}`, `desktop/toplevel.cpp`)

Snapped windows store a 2D rational grid slot (`SnapSlot`: columns
`[col, col + col_span)` of `cols` and rows `[row, row + row_span)` of `rows`)
instead of a fixed enum, so halves, quarters, thirds, two-thirds, and dynamic
multi-column / multi-row layouts share one gap-free geometry, tiled-edge, and
output-relocation path (`x = area.x + area.width * col / cols`, same for `y`).

- **Outer edges and corner splits.** `snap_hit_at_point()` checks the output's
  outer 24 px edges and 96 px corners first. When no snapped windows are visible
  on the output, the outer edges keep their classic behavior (top edge maximizes,
  left/right/bottom halves, four quarters). Once snapped windows exist, the top
  edge acts like any other snap edge instead of maximizing: empty space at an
  outer edge takes the full half if it fits or clips to the open grid area on a
  12-unit common grid; an occupied outer edge splits or inserts a row/column
  into that column/row (or replaces that cell once capped), and corners over a
  full-width row split it horizontally. Hotkey/menu quarter snaps share the
  same column/row companion split via `snap_companion_reflow()`.
- **Visible interior seams.** Non-dragged windows on the output and active
  workspace are walked front-to-back in scene order (`layers.above`, then
  `layers.toplevels`), stopping at any maximized window and skipping snapped
  windows occluded by a higher-z snapped slot; floating windows covering `(lx, ly)`
  suppress seams and corner splits underneath them.
- **Gap fill vs. reflow (both axes).** Dwelling on an interior edge bordering an
  empty column or row fills that slot without moving other windows. Dwelling on
  a shared vertical or horizontal seam inserts a new column or row and reflows
  that axis equally (column reflow preserves each column's stacked rows; row
  reflow scopes to the column under the pointer, or full-width row bands when
  full-width rows are present), capped at `kMaxSnapColumns` / `kMaxSnapRows` (4)
  and `kMinSnapColumnWidth` (320 logical px) / `kMinSnapRowHeight` (200 logical
  px). `BiomeSnap` holds no raw toplevel pointers; `snap_drag_finish()`
  re-evaluates reflow against the live scene at drop time so windows closed
  mid-dwell never dangle.
- **Keybindings and snap menu.** Five unbound `[Keybindings]` actions
  (`snap-left-third`, `snap-center-third`, `snap-right-third`,
  `snap-left-two-thirds`, `snap-right-two-thirds`) are exposed through `biome.json`;
  the maximize-button snap menu stays halves and quarters only.
- **Linked resizing.** A resize of a snapped window's interior edge drags the
  whole line under it (`snap_shared_line()`): every window on a column divider,
  or, for row dividers inside a column, only the windows touching along it (the
  axes swap once a full-width row exists). Only screen edges dragged: the window
  detaches as before. Windows stay in their grid cell; moved edges are stored in
  `SnapSlot` as positions in 1/60000 of the area, so linked windows share the
  exact same value and stay gap-free on any output size.
- **Unequal layouts.** Snapping into a cell adopts the moved lines of its
  neighbors (`glue_slot()`), so new windows fill what is left. Inserting a
  column or row evens out that axis and keeps the other.
- **Positioning mid-drag.** Linked xdg windows are placed on each commit from the
  size they drew (`snap_resize_commit()`); waiting for the newest serial would
  freeze slow clients. The final layout goes through `reposition_pending`.
  Membership is a per-window edge mask, so there are no pointers to dangle.
