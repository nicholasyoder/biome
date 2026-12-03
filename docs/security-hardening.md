# Security Hardening Design Notes (0.6.0)

Pre-implementation notes for Biome 0.6.0's `security-context-v1`, global
filtering, and lock/input hardening items in [`docs/roadmap.md`](roadmap.md).

## Global filtering

Install `wl_display_set_global_filter()` **before** creating any Wayland
global in `core/main.cpp`, so untrusted clients never see privileged globals
in the registry (and libwayland rejects guessed-name bind attempts).

### Privileged global deny-list

Withhold all of the following from sandboxed clients and from Xwayland itself:

- **Screen & window capture:** `zwlr_screencopy_manager_v1`,
  `ext_image_copy_capture_manager_v1`,
  `ext_output_image_capture_source_manager_v1`,
  `ext_foreign_toplevel_image_capture_source_manager_v1`
- **Window & workspace management:** `ext_foreign_toplevel_list_v1`,
  `zwlr_foreign_toplevel_manager_v1`, `ext_workspace_manager_v1`
- **Unfocused clipboard:** `zwlr_data_control_manager_v1`,
  `ext_data_control_manager_v1`
- **Synthetic input:** `zwlr_virtual_pointer_manager_v1`,
  `zwp_virtual_keyboard_manager_v1` (remain available to unsandboxed OSK /
  remote-desktop tools)
- **Outputs, power, gamma & shell chrome:** `zwlr_output_manager_v1`,
  `zwlr_output_power_manager_v1`, `zwlr_gamma_control_manager_v1`,
  `zwlr_layer_shell_v1`, `ext_session_lock_manager_v1`
- **Idle & sandbox minting:** `ext_idle_notifier_v1`,
  `wp_security_context_manager_v1` (sandboxed clients must not mint new
  security contexts)

Additionally, hide `xwayland->shell_v1->global` from every client other than
the Xwayland server `wl_client`.

### Fail-closed client classification

1. Create `wlr_security_context_manager_v1_create(server->display)` and check
   `wlr_security_context_manager_v1_lookup_client(mgr, client)` first (covers
   Flatpak 1.15+ and any `wp_security_context_v1` sandbox).
2. Cache the trust classification per `wl_client` with a
   `wl_client_add_destroy_listener()` so repeated global-filter callbacks do
   zero syscalls.
3. **Defense-in-depth fallback** (for older Flatpak or Snap sandboxes that do
   not yet use `security-context-v1`):
   - Fetch peer identity with `SO_PEERPIDFD` (Linux 6.5+, always present on
     Fedora 45; avoids PID-reuse TOCTOU) and verify `pidfd` matches
     `wl_client_get_credentials()` PID.
   - Inspect `/proc/<pid>/root` via `openat(..., O_NOFOLLOW | O_NONBLOCK)`
     for `/.flatpak-info`, AppArmor `snap.*` labels, or read-only
     `/meta/snap.yaml` (when root differs from host `/`).
   - Re-verify `pidfd` is still alive (`poll(pidfd, 0) == 0`) after reading.
4. **Fail closed:** if peer inspection fails (non-dumpable process, different
   PID namespace, exited process, missing `SO_PEERPIDFD`), treat the client as
   sandboxed.

> **Cross-process ordering invariant:** Any trusted client that drops
> `PR_SET_DUMPABLE` (such as a hardened lockscreen) must call
> `prctl(PR_SET_DUMPABLE, 0)` **after** connecting to the compositor and
> completing its initial Wayland registry roundtrip, or the fail-closed
> `/proc/<pid>` check will classify it as untrusted and hide
> `ext-session-lock-v1`.

## Lock and input hardening

- **Drag-and-drop while locked (`core/input.cpp`):** `seat_request_start_drag()`
  currently validates the pointer/touch serial without checking
  `!server->session_locked`. A pre-lock serial can still be valid in wlroots;
  reject drag starts unconditionally while `server->session_locked`.
- **Foreign-toplevel capture while locked (`desktop/foreign_toplevel.cpp`):**
  `foreign_toplevel_set_capture_blank()` already disables `capture_scene`
  while locked, but `handle_capture_request()` still accepts new requests and
  leaves existing capture sources alive. Reject new foreign-toplevel capture
  requests while locked and destroy active capture sources when entering lock
  so a client cannot hold a live handle across a lock cycle.
- **Global shortcuts during modal overlays (`core/keybindings.cpp`):**
  Currently shortcuts only gate on `server->session_locked`. Also suppress
  non-VT global shortcuts while `layer_shell_exclusive_focus()` returns an
  `overlay`-layer surface (e.g. `forest-logout`), so launchers or workspace
  switches cannot fire behind a modal system prompt.
- **Untrusted `app_icon` loading (`desktop/app_icon.cpp`):**
  - Reject `/` and `..` in `app_id` before building file paths.
  - Open icon/desktop files with `O_NONBLOCK | O_CLOEXEC` and verify
    `S_ISREG(st.st_mode)` before reading so a malicious symlink to a FIFO or
    device node cannot wedge the compositor thread.
  - Enforce bounded file-size (e.g. 8 MiB) and decoded-image-dimension (e.g.
    4096×4096) caps.
