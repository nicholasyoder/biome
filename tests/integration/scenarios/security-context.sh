# SPDX-License-Identifier: LGPL-3.0-or-later

# Privileged globals are visible to trusted clients, withheld from security-context-v1
# sandboxes and pre-connect non-dumpable clients, cached across post-connect PR_SET_DUMPABLE,
# and xwayland_shell_v1 is hidden from non-Xwayland clients.
start_biome 1
PRIVILEGED_GLOBALS=(
    zwlr_screencopy_manager_v1
    ext_image_copy_capture_manager_v1
    ext_output_image_capture_source_manager_v1
    ext_foreign_toplevel_image_capture_source_manager_v1
    ext_foreign_toplevel_list_v1
    zwlr_foreign_toplevel_manager_v1
    ext_workspace_manager_v1
    zwlr_data_control_manager_v1
    ext_data_control_manager_v1
    zwlr_virtual_pointer_manager_v1
    zwp_virtual_keyboard_manager_v1
    zwp_input_method_manager_v2
    zwlr_output_manager_v1
    zwlr_output_power_manager_v1
    zwlr_gamma_control_manager_v1
    zwlr_layer_shell_v1
    ext_session_lock_manager_v1
    ext_idle_notifier_v1
    wp_security_context_manager_v1
)
"$CLIENT" globals > "$RT/client-trusted.log" || fail "trusted globals failed"
for g in "${PRIVILEGED_GLOBALS[@]}"; do
    grep -Eq "^global [0-9]+ $g " "$RT/client-trusted.log" || fail "trusted client missing $g"
done
grep -Eq "^global [0-9]+ xwayland_shell_v1 " "$RT/client-trusted.log" && fail "trusted client saw xwayland_shell_v1"

# Mint a security-context-v1 listener socket and connect a sandboxed client through it.
client secctx sec-ctx "$RT/sandbox.sock"
wait_for "$RT/client-secctx.log" "^listening$" || fail "sec-ctx listener not ready"

WAYLAND_DISPLAY=sandbox.sock "$CLIENT" globals > "$RT/client-sandboxed.log" || fail "sandboxed globals failed"
for g in "${PRIVILEGED_GLOBALS[@]}" xwayland_shell_v1; do
    grep -Eq "^global [0-9]+ $g " "$RT/client-sandboxed.log" && fail "sandboxed client saw $g"
done
for g in wl_compositor xdg_wm_base wl_seat wl_shm zwp_idle_inhibit_manager_v1 zxdg_output_manager_v1; do
    grep -Eq "^global [0-9]+ $g " "$RT/client-sandboxed.log" || fail "sandboxed client missing normal global $g"
done

# Guessed-name bind of a withheld global must be rejected by libwayland.
lock_id=$(awk '$3 == "ext_session_lock_manager_v1" { print $2; exit }' "$RT/client-trusted.log")
[ -n "$lock_id" ] || fail "could not find lock global id"
WAYLAND_DISPLAY=sandbox.sock "$CLIENT" bind-guess "$lock_id" > "$RT/client-guess.log" 2>&1 || fail "bind-guess did not reject"
grep -qx "bind-rejected" "$RT/client-guess.log" || fail "guessed bind was not rejected"

# Sandboxed client can still map a normal xdg toplevel (kept alive into teardown).
WAYLAND_DISPLAY=sandbox.sock "$CLIENT" win sandboxed > "$RT/client-sbwin.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-sbwin.log" "^ready$" || fail "sandboxed window did not map"

# Pre-connect PR_SET_DUMPABLE=0 fails closed; post-roundtrip drop keeps cached trust.
"$CLIENT" globals nondumpable-before > "$RT/client-nd-before.log" || fail "nondumpable-before failed"
for g in "${PRIVILEGED_GLOBALS[@]}" xwayland_shell_v1; do
    grep -Eq "^global [0-9]+ $g " "$RT/client-nd-before.log" && fail "nondumpable-before saw $g"
done
grep -Eq "^global [0-9]+ wl_compositor " "$RT/client-nd-before.log" || fail "nondumpable-before missing wl_compositor"

"$CLIENT" globals nondumpable-after > "$RT/client-nd-after.log" || fail "nondumpable-after failed"
grep -qx "post-dumpable-trusted" "$RT/client-nd-after.log" || fail "post-connect dumpable drop lost cached trust"

# Clean teardown with live committed security context and live sandboxed client.
stop_biome
