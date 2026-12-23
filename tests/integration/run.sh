#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Headless biome scenarios. Usage (under dbus-run-session):
#   run.sh <biome> <client> <shim.so> <scenario>
set -u

BIOME=$1 CLIENT=$2 SHIM=$3 SCENARIO=$4

RT=$(mktemp -d /tmp/biome-itest.XXXXXX)
chmod 700 "$RT"
mkdir -p "$RT/cfg"
export XDG_RUNTIME_DIR=$RT XDG_CONFIG_HOME=$RT/cfg
unset WAYLAND_DISPLAY DISPLAY
ulimit -c 0

BIOME_PID=
CLIENT_PIDS=()

cleanup() {
    for p in "${CLIENT_PIDS[@]}"; do kill "$p" 2>/dev/null; done
    [ -n "$BIOME_PID" ] && kill -9 "$BIOME_PID" 2>/dev/null
    if [ "${KEEP:-0}" = 1 ]; then echo "logs kept in $RT"; else rm -rf "$RT"; fi
}
trap cleanup EXIT

fail() {
    echo "FAIL: $*"
    echo "--- biome.log (tail)"
    tail -n 40 "$RT/biome.log" 2>/dev/null
    for f in "$RT"/client-*.log; do [ -e "$f" ] && { echo "--- $f"; cat "$f"; }; done
    exit 1
}

# wait_for <file> <regex> [timeout seconds]
wait_for() {
    local deadline=$(( $(date +%s%N) / 1000000 + ${3:-5} * 1000 ))
    while ! grep -Eq "$2" "$1" 2>/dev/null; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && return 1
        sleep 0.05
    done
}

# start_biome <outputs> [biome args...]
start_biome() {
    local outputs=$1; shift
    LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=$outputs WLR_RENDERER=pixman \
        WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" "$@" > "$RT/biome.log" 2>&1 &
    BIOME_PID=$!
    wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "biome did not start"
    export WAYLAND_DISPLAY=$(sed -n 's/.*Running Biome on WAYLAND_DISPLAY=//p' "$RT/biome.log" | head -1)
}

# client <name> <args...>: background client logging to client-<name>.log
client() {
    local name=$1; shift
    "$CLIENT" "$@" > "$RT/client-$name.log" 2>&1 &
    CLIENT_PIDS+=($!)
}

# Exit biome with SIGTERM; teardown must not abort.
stop_biome() {
    kill -0 "$BIOME_PID" 2>/dev/null || fail "biome died"
    kill -TERM "$BIOME_PID"
    local i
    for i in $(seq 100); do kill -0 "$BIOME_PID" 2>/dev/null || break; sleep 0.1; done
    wait "$BIOME_PID"
    local status=$?
    BIOME_PID=
    [ "$status" = 0 ] || fail "biome exited with $status after SIGTERM"
}

# pen <command>...: run shim tablet commands (see run_pen_command in shim.c)
pen() {
    printf '%s\n' "$@" > "$RT/pen.tmp"
    mv "$RT/pen.tmp" "$RT/pen"
    local i
    for i in $(seq 100); do [ -e "$RT/pen" ] || break; sleep 0.05; done
    [ ! -e "$RT/pen" ] || fail "pen commands not consumed: $*"
    sleep 0.1
}

# has <client> <regex>: a line that must arrive (soon)
has() { wait_for "$RT/client-$1.log" "$2" || fail "$1: missing '$2'"; }
hasnt() { ! grep -Eq "$2" "$RT/client-$1.log" || fail "$1: unexpected '$2'"; }

case "$SCENARIO" in
startup-exit)
    # Exits with the -s command, through teardown with live clients of each kind.
    printf '%s win a > %s/client-win.log &\n%s panel > %s/client-panel.log &\n%s lock > %s/client-lock.log &\nsleep 1\nexit 7\n' \
        "$CLIENT" "$RT" "$CLIENT" "$RT" "$CLIENT" "$RT" > "$RT/startup.sh"
    start_biome 1 -s "sh $RT/startup.sh"
    for i in $(seq 150); do kill -0 "$BIOME_PID" 2>/dev/null || break; sleep 0.1; done
    wait "$BIOME_PID"
    status=$?
    BIOME_PID=
    [ "$status" = 7 ] || fail "biome exited with $status, expected 7"
    grep -q locked "$RT/client-lock.log" || fail "lock never confirmed"
    ;;
sigterm)
    start_biome 2
    client win win a
    client panel panel
    wait_for "$RT/client-win.log" ready || fail "window not mapped"
    wait_for "$RT/client-panel.log" ready || fail "panel not configured"
    client lock lock
    wait_for "$RT/client-lock.log" locked || fail "not locked"
    stop_biome
    ;;
remap)
    start_biome 1
    client a win a remap
    client b win b ssd
    wait_for "$RT/client-a.log" ready || fail "window a not remapped"
    wait_for "$RT/client-b.log" ready || fail "window b not mapped"
    grep -q "decoration server-side" "$RT/client-b.log" || fail "window b not server-decorated"
    stop_biome
    ;;
lock-outputs-off)
    start_biome 1
    "$CLIENT" power off || fail "power off"
    client lock lock
    wait_for "$RT/client-lock.log" locked 3 || fail "locked never sent with outputs off"
    "$CLIENT" power on || fail "power on"
    stop_biome
    ;;
lock-unplug)
    # Lock focus with a window under it, then unplug the focused lock surface's output.
    start_biome 2
    client win win a
    wait_for "$RT/client-win.log" "enter window" || fail "window not focused"
    client lock lock
    wait_for "$RT/client-lock.log" locked || fail "not locked"
    wait_for "$RT/client-lock.log" "enter HEADLESS" || fail "lock surface not focused"
    focused=$(sed -n 's/^enter //p' "$RT/client-lock.log" | tail -1)
    touch "$RT/key-30"
    wait_for "$RT/client-lock.log" "^key 30" || fail "key not delivered to lock surface"
    touch "$RT/unplug-$focused"
    wait_for "$RT/client-lock.log" "output-removed $focused" || fail "output not removed"
    other=HEADLESS-1
    [ "$focused" = HEADLESS-1 ] && other=HEADLESS-2
    wait_for "$RT/client-lock.log" "enter $other" || fail "focus not moved to $other"
    touch "$RT/key-30"
    for i in $(seq 100); do [ "$(grep -c '^key 30' "$RT/client-lock.log")" -ge 2 ] && break; sleep 0.05; done
    [ "$(grep -c '^key 30' "$RT/client-lock.log")" -ge 2 ] || fail "key lost after unplug"
    grep -q "^key" "$RT/client-win.log" && fail "window received a key while locked"
    stop_biome
    ;;
lock-hardening)
    # While locked: drag starts are rejected even with a live pointer press serial,
    # active per-toplevel capture sessions are revoked, new capture requests are
    # inert, pre-lock handles stay inert after unlock, and fresh captures resume.
    start_biome 1
    client win win a
    wait_for "$RT/client-win.log" "^ready$" || fail "window not mapped"

    mkfifo "$RT/cap.in"
    exec 3<>"$RT/cap.in"
    "$CLIENT" capture < "$RT/cap.in" > "$RT/client-cap.log" 2>&1 &
    CLIENT_PIDS+=($!)
    wait_for "$RT/client-cap.log" "^toplevel-ready$" || fail "capture client did not see toplevel"

    printf 'start pre\n' >&3
    wait_for "$RT/client-cap.log" "^capture pre done$" || fail "pre-lock capture session did not start"

    client lock lock drag-on-click
    LOCK_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-lock.log" "^locked$" || fail "not locked"
    wait_for "$RT/client-cap.log" "^capture pre stopped$" || fail "active capture was not revoked on lock"

    # New capture request while locked yields an inert source (immediately stopped).
    printf 'start during\n' >&3
    wait_for "$RT/client-cap.log" "^capture during stopped$" || fail "capture while locked was not rejected"
    grep -qx "capture during done" "$RT/client-cap.log" && fail "capture while locked unexpectedly succeeded"

    # Pointer press on lock surface gives a live grab serial; start_drag must still be cancelled.
    client vptr vptr HEADLESS-1 press-hold
    VPTR_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-lock.log" "^drag-requested$" || fail "lock surface did not request drag"
    wait_for "$RT/client-lock.log" "^drag-cancelled$" || fail "drag while locked was not rejected"
    kill "$VPTR_PID" 2>/dev/null

    # Unlock: pre-lock capture source handle remains inert; fresh source works again.
    kill -USR1 "$LOCK_PID"
    wait_for "$RT/client-lock.log" "^unlocked$" || fail "lock did not unlock"
    printf 'reuse pre after-old\n' >&3
    wait_for "$RT/client-cap.log" "^capture after-old stopped$" || fail "pre-lock source handle stayed live across lock"
    grep -qx "capture after-old done" "$RT/client-cap.log" && fail "pre-lock source handle unexpectedly worked after unlock"

    printf 'start after-new\n' >&3
    wait_for "$RT/client-cap.log" "^capture after-new done$" || fail "fresh capture after unlock failed"
    printf 'quit\n' >&3
    exec 3>&-
    stop_biome
    ;;
overlay-shortcuts)
    # Exclusive overlay suppresses non-VT global shortcuts (workspace switch),
    # keeps VT switching active, and leaves non-overlay (top) layer surfaces unaffected.
    start_biome 1
    client win win a
    wait_for "$RT/client-win.log" "^enter window$" || fail "window not focused"

    client overlay layer overlay exclusive
    OVERLAY_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-overlay.log" "^ready$" || fail "overlay not ready"
    wait_for "$RT/client-overlay.log" "^enter HEADLESS-1$" || fail "overlay did not get exclusive focus"

    # Ctrl+Alt+2 must reach the overlay and NOT switch away from workspace 0.
    "$CLIENT" vchord ctrl-alt-2 > "$RT/client-vchord1.log" || fail "vchord ctrl-alt-2 failed"
    wait_for "$RT/client-overlay.log" "^key 3$" || fail "Ctrl+Alt+2 was not delivered to exclusive overlay"
    "$CLIENT" workspaces - > "$RT/client-ws1.log" || fail "workspaces query 1 failed"
    grep -qx "workspace id=0 name=1 active" "$RT/client-ws1.log" || fail "workspace switched behind exclusive overlay"

    # Ctrl+Alt+F1 (VT switch) must still be swallowed by Biome, not delivered to overlay.
    "$CLIENT" vchord ctrl-alt-f1 > "$RT/client-vchord2.log" || fail "vchord ctrl-alt-f1 failed"
    grep -qx "key 59" "$RT/client-overlay.log" && fail "VT switch key leaked to overlay"

    kill "$OVERLAY_PID" 2>/dev/null
    wait "$OVERLAY_PID" 2>/dev/null || true

    # Exclusive top-layer surface does NOT suppress workspace shortcuts.
    client top layer top exclusive
    wait_for "$RT/client-top.log" "^ready$" || fail "top layer not ready"
    wait_for "$RT/client-top.log" "^enter HEADLESS-1$" || fail "top layer did not get exclusive focus"
    "$CLIENT" vchord ctrl-alt-2 > "$RT/client-vchord3.log" || fail "vchord ctrl-alt-2 on top failed"
    "$CLIENT" workspaces - > "$RT/client-ws2.log" || fail "workspaces query 2 failed"
    grep -qx "workspace id=1 name=2 active" "$RT/client-ws2.log" || fail "Ctrl+Alt+2 did not switch workspace with top layer"
    grep -qx "key 3" "$RT/client-top.log" && fail "Ctrl+Alt+2 leaked to top layer"

    stop_biome
    ;;
workspaces)
    # ext-workspace ids are the org.biome.Workspaces numbers.
    start_biome 1
    "$CLIENT" workspaces 2 > "$RT/client-ws.log" || fail "workspace client failed"
    head -4 "$RT/client-ws.log" | grep -qx "workspace id=0 name=1 active" || fail "workspace 0 not first/active"
    grep -qx "workspace id=3 name=4" "$RT/client-ws.log" || fail "workspace 3 missing"
    sed -n '/after-activate/,$p' "$RT/client-ws.log" | grep -qx "workspace id=2 name=3 active" ||
        fail "activate did not switch to workspace 2"
    stop_biome
    ;;
presentation)
    start_biome 1
    "$CLIENT" presentation > "$RT/client-pres.log" || fail "presentation client failed"
    grep -qx "presentation version=2 clock=monotonic" "$RT/client-pres.log" || fail "bad presentation global/clock_id"
    grep -qx "superseded discarded" "$RT/client-pres.log" || fail "superseded commit not discarded"
    grep -qx "shown sync_output HEADLESS-1" "$RT/client-pres.log" || fail "missing sync_output"
    grep -Eq "^shown presented sec=[0-9]+ nsec=[0-9]+ refresh=[0-9]+$" "$RT/client-pres.log" ||
        fail "missing presented event"
    stop_biome
    ;;
virtual-input)
    # Virtual keyboard + virtual pointer with a physical (shim) keyboard present,
    # including seat-keyboard restoration, output-mapped pointer + unplug, and teardown.
    start_biome 2
    client win win a
    wait_for "$RT/client-win.log" "enter window" || fail "window not focused"
    "$CLIENT" vkey 30 > "$RT/client-vkey.log" || fail "vkey failed"
    wait_for "$RT/client-win.log" "^key 30" || fail "virtual key not delivered"
    # Physical keyboard must still work after the virtual keyboard disconnects.
    touch "$RT/key-30"
    for i in $(seq 100); do [ "$(grep -c '^key 30' "$RT/client-win.log")" -ge 2 ] && break; sleep 0.05; done
    [ "$(grep -c '^key 30' "$RT/client-win.log")" -ge 2 ] || fail "physical keyboard lost after virtual keyboard disconnect"
    # Virtual pointer events on the output where the window mapped.
    wait_for "$RT/client-win.log" "^surface-enter HEADLESS" || fail "window output unknown"
    win_out=$(sed -n 's/^surface-enter //p' "$RT/client-win.log" | tail -1)
    other_out=HEADLESS-1
    [ "$win_out" = HEADLESS-1 ] && other_out=HEADLESS-2
    "$CLIENT" vptr "$win_out" > "$RT/client-vptr1.log" || fail "vptr failed"
    wait_for "$RT/client-win.log" "^pointer-enter window" || fail "virtual pointer enter missing"
    wait_for "$RT/client-win.log" "^pointer-motion" || fail "virtual pointer motion missing"
    wait_for "$RT/client-win.log" "^pointer-button 272 pressed" || fail "virtual pointer press missing"
    wait_for "$RT/client-win.log" "^pointer-button 272 released" || fail "virtual pointer release missing"
    wait_for "$RT/client-win.log" "^pointer-axis 0" || fail "virtual pointer axis missing"
    # Virtual pointer mapped to the other output survives unplugging it; teardown with live virtual devices.
    client vptr2 vptr "$other_out" hold
    wait_for "$RT/client-vptr2.log" "vptr-done" || fail "vptr2 not ready"
    client vkey2 vkey 30 hold
    wait_for "$RT/client-vkey2.log" "vkey-done" || fail "vkey2 not ready"
    touch "$RT/unplug-$other_out"
    wait_for "$RT/client-vptr2.log" "vptr-after-unplug" || fail "vptr2 did not survive output unplug"
    stop_biome
    # Keyboardless startup (no shim): window maps before any keyboard exists,
    # then a virtual keyboard attaches and types into it.
    WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=pixman \
        WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
    BIOME_PID=$!
    wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "keyboardless biome did not start"
    export WAYLAND_DISPLAY=$(sed -n 's/.*Running Biome on WAYLAND_DISPLAY=//p' "$RT/biome.log" | head -1)
    client win2 win a
    wait_for "$RT/client-win2.log" ready || fail "window not mapped keyboardless"
    "$CLIENT" vkey 30 > "$RT/client-vkey-nokb.log" || fail "vkey keyboardless failed"
    wait_for "$RT/client-win2.log" "enter window" || fail "keyboardless window never got enter"
    wait_for "$RT/client-win2.log" "^key 30" || fail "keyboardless virtual key not delivered"
    "$CLIENT" vptr - > "$RT/client-vptr-any.log" || fail "unmapped vptr failed"
    wait_for "$RT/client-win2.log" "^pointer-button 272 released" || fail "unmapped virtual pointer click missing"
    stop_biome
    ;;
data-control)
    # ext-data-control-v1 clipboard + primary selection transfer and clear,
    # while keeping legacy zwlr_data_control_manager_v1 advertised.
    start_biome 1
    client watch dc-watch
    wait_for "$RT/client-watch.log" "^watching$" || fail "dc-watch did not start"
    grep -qx "globals ext=1 wlr=2" "$RT/client-watch.log" || fail "expected ext=1 and legacy wlr=2 data-control globals"
    grep -qx "selection null" "$RT/client-watch.log" || fail "missing initial selection null"
    grep -qx "primary null" "$RT/client-watch.log" || fail "missing initial primary null"
    client set1 dc-set clipboard hello-ext
    wait_for "$RT/client-set1.log" "^serving$" || fail "clipboard source did not start"
    wait_for "$RT/client-watch.log" "^selection hello-ext$" || fail "clipboard transfer failed"
    wait_for "$RT/client-set1.log" "^sent text/plain;charset=utf-8$" || fail "source did not log send"
    client set2 dc-set primary hello-primary
    wait_for "$RT/client-set2.log" "^serving$" || fail "primary source did not start"
    wait_for "$RT/client-watch.log" "^primary hello-primary$" || fail "primary transfer failed"
    grep -qx "cancelled" "$RT/client-set1.log" && fail "setting primary cancelled clipboard source"
    "$CLIENT" dc-set clipboard clear > "$RT/client-clear.log" || fail "clipboard clear failed"
    wait_for "$RT/client-set1.log" "^cancelled$" || fail "clipboard clear did not cancel source"
    for i in $(seq 100); do [ "$(grep -cx 'selection null' "$RT/client-watch.log")" -ge 2 ] && break; sleep 0.05; done
    [ "$(grep -cx 'selection null' "$RT/client-watch.log")" -ge 2 ] || fail "watcher did not see selection cleared"
    # Teardown with live data-control devices and an active primary selection.
    stop_biome
    ;;
security-context)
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
    ;;
renderer-lost)
    start_biome 2
    client win win a ssd
    client panel panel
    wait_for "$RT/client-win.log" ready || fail "window a not mapped"
    wait_for "$RT/client-panel.log" ready || fail "panel not mapped"

    # Rate-limit GL_CONTEXT_LOST bursts (50 emitted -> at most 5 logged).
    touch "$RT/spam-gl-lost"
    wait_for "$RT/biome.log" "SHIM: spammed gl lost" || fail "gl lost spam did not run"
    gl_lines=$(grep -c "GL_CONTEXT_LOST" "$RT/biome.log")
    [ "$gl_lines" -eq 5 ] || fail "expected 5 GL_CONTEXT_LOST lines, got $gl_lines"

    # Trigger GPU reset with one transient autocreate failure to exercise retry backoff.
    touch "$RT/fail-next-renderer"
    touch "$RT/renderer-lost"
    wait_for "$RT/biome.log" "Retrying renderer recreation" || fail "retry not scheduled"
    wait_for "$RT/biome.log" "Renderer re-created after GPU reset" || fail "renderer not recreated"
    grep -q "suppressed 45 GPU context-lost log messages" "$RT/biome.log" || fail "suppressed count not flushed"

    # Compositor continues mapping and decorating new windows on the new renderer.
    client win2 win b ssd
    wait_for "$RT/client-win2.log" ready || fail "window b not mapped after recovery"
    grep -q "decoration server-side" "$RT/client-win2.log" || fail "window b not server-decorated"

    # A second GPU reset confirms events.lost was re-attached to the new renderer.
    touch "$RT/renderer-lost"
    wait_for "$RT/biome.log" "SHIM: emitted renderer lost" || fail "second reset not emitted"
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -c "Renderer re-created after GPU reset" "$RT/biome.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "second renderer recovery did not complete"
        sleep 0.05
    done

    stop_biome
    ;;
explicit-sync)
    # Pixman has no DRM timeline support, so linux-drm-syncobj-v1 must not be advertised.
    start_biome 1
    "$CLIENT" globals > "$RT/client-pixman.log" || fail "pixman globals failed"
    grep -Eq "^global [0-9]+ wp_linux_drm_syncobj_manager_v1 " "$RT/client-pixman.log" &&
        fail "linux-drm-syncobj-v1 advertised under pixman"
    stop_biome

    # Exercise full acquire/release timelines on headless GLES2 when a DRM render node is present.
    drm_node=
    for n in /dev/dri/renderD*; do
        if [ -r "$n" ] && [ -w "$n" ]; then
            drm_node=$n
            break
        fi
    done
    if [ -z "$drm_node" ]; then
        echo "NOTE: no writable /dev/dri/renderD* node; skipping GPU explicit-sync check"
    else
        LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=gles2 \
            WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
        BIOME_PID=$!
        wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "gles2 biome did not start"
        export WAYLAND_DISPLAY=$(sed -n 's/.*Running Biome on WAYLAND_DISPLAY=//p' "$RT/biome.log" | head -1)
        grep -q "Explicit sync (linux-drm-syncobj-v1) enabled" "$RT/biome.log" ||
            fail "explicit sync not enabled on gles2"

        "$CLIENT" globals > "$RT/client-trusted.log" || fail "trusted globals failed"
        grep -Eq "^global [0-9]+ wp_linux_drm_syncobj_manager_v1 1$" "$RT/client-trusted.log" ||
            fail "wp_linux_drm_syncobj_manager_v1 missing for trusted client"

        # Must also remain available to sandboxed (security-context-v1) clients.
        client secctx sec-ctx "$RT/sandbox.sock"
        wait_for "$RT/client-secctx.log" "^listening$" || fail "sec-ctx listener not ready"
        WAYLAND_DISPLAY=sandbox.sock "$CLIENT" globals > "$RT/client-sandboxed.log" || fail "sandboxed globals failed"
        grep -Eq "^global [0-9]+ wp_linux_drm_syncobj_manager_v1 1$" "$RT/client-sandboxed.log" ||
            fail "wp_linux_drm_syncobj_manager_v1 withheld from sandboxed client"

        client sync explicit-sync "$drm_node" hold
        wait_for "$RT/client-sync.log" "^syncobj version=1$" || fail "explicit-sync client did not bind"
        wait_for "$RT/client-sync.log" "^commit1 presented$" || fail "explicit-sync commit1 not presented"
        wait_for "$RT/client-sync.log" "^release1 signaled$" || fail "explicit-sync release1 not signaled"
        wait_for "$RT/client-sync.log" "^holding$" || fail "explicit-sync client did not reach hold"

        # Clean teardown with live explicit-sync surface and timelines.
        stop_biome
    fi
    ;;
shortcuts-inhibit)
    start_biome 1

    # Exposed to both trusted and sandboxed clients.
    "$CLIENT" globals > "$RT/client-trusted.log" || fail "trusted globals failed"
    grep -Eq "^global [0-9]+ zwp_keyboard_shortcuts_inhibit_manager_v1 1$" "$RT/client-trusted.log" ||
        fail "shortcuts-inhibit missing for trusted client"

    client secctx sec-ctx "$RT/sandbox.sock"
    wait_for "$RT/client-secctx.log" "^listening$" || fail "sec-ctx listener not ready"
    WAYLAND_DISPLAY=sandbox.sock "$CLIENT" globals > "$RT/client-sandboxed.log" || fail "sandboxed globals failed"
    grep -Eq "^global [0-9]+ zwp_keyboard_shortcuts_inhibit_manager_v1 1$" "$RT/client-sandboxed.log" ||
        fail "shortcuts-inhibit withheld from sandboxed client"

    # Focused window with active inhibitor suppresses workspace switch and Alt+Tab,
    # while keeping Ctrl+Alt+F1 VT switch swallowed by Biome.
    client wina win a inhibit
    WINA_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-wina.log" "^ready$" || fail "window a not ready"
    wait_for "$RT/client-wina.log" "^enter window$" || fail "window a not focused"
    wait_for "$RT/client-wina.log" "^inhibitor active$" || fail "inhibitor not activated"

    "$CLIENT" vchord ctrl-alt-2 > "$RT/client-vchord1.log" || fail "vchord ctrl-alt-2 failed"
    wait_for "$RT/client-wina.log" "^key 3$" || fail "Ctrl+Alt+2 was not forwarded to inhibiting window"
    "$CLIENT" workspaces - > "$RT/client-ws1.log" || fail "workspaces query 1 failed"
    grep -qx "workspace id=0 name=1 active" "$RT/client-ws1.log" || fail "workspace switched while inhibited"

    "$CLIENT" vchord alt-tab > "$RT/client-vchord2.log" || fail "vchord alt-tab failed"
    wait_for "$RT/client-wina.log" "^key 15$" || fail "Alt+Tab was not forwarded to inhibiting window"

    "$CLIENT" vchord ctrl-alt-f1 > "$RT/client-vchord3.log" || fail "vchord ctrl-alt-f1 failed"
    grep -qx "key 59" "$RT/client-wina.log" && fail "VT switch key leaked to inhibiting window"

    # Focus moving to another window restores shortcuts without emitting inactive.
    client winb win b
    WINB_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-winb.log" "^enter window$" || fail "window b not focused"
    grep -qx "inhibitor inactive" "$RT/client-wina.log" && fail "focus loss emitted inactive"

    "$CLIENT" vchord ctrl-alt-2 > "$RT/client-vchord4.log" || fail "vchord ctrl-alt-2 on window b failed"
    "$CLIENT" workspaces - > "$RT/client-ws2.log" || fail "workspaces query 2 failed"
    grep -qx "workspace id=1 name=2 active" "$RT/client-ws2.log" || fail "shortcuts not restored when focus left inhibiting window"

    # Returning focus to window a re-applies inhibition automatically.
    "$CLIENT" workspaces 0 > "$RT/client-ws3.log" || fail "workspace return to 0 failed"
    kill "$WINB_PID" 2>/dev/null
    wait "$WINB_PID" 2>/dev/null || true
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -cx "enter window" "$RT/client-wina.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "window a did not regain focus"
        sleep 0.05
    done
    "$CLIENT" vchord ctrl-alt-2 > "$RT/client-vchord5.log" || fail "vchord ctrl-alt-2 after refocus failed"
    "$CLIENT" workspaces - > "$RT/client-ws4.log" || fail "workspaces query 4 failed"
    grep -qx "workspace id=0 name=1 active" "$RT/client-ws4.log" || fail "inhibition did not resume on refocus"

    # Destroying the inhibitor restores shortcuts immediately while window a stays focused.
    kill -USR1 "$WINA_PID"
    wait_for "$RT/client-wina.log" "^inhibitor destroyed$" || fail "inhibitor not destroyed"
    "$CLIENT" vchord ctrl-alt-2 > "$RT/client-vchord6.log" || fail "vchord ctrl-alt-2 after destroy failed"
    "$CLIENT" workspaces - > "$RT/client-ws5.log" || fail "workspaces query 5 failed"
    grep -qx "workspace id=1 name=2 active" "$RT/client-ws5.log" || fail "shortcuts not restored after inhibitor destroy"

    # Clean teardown with a live inhibitor.
    client winc win c inhibit
    wait_for "$RT/client-winc.log" "^inhibitor active$" || fail "window c inhibitor not active"
    stop_biome
    ;;
surface-protocols)
    # Configure scale=2 on HEADLESS-1 to verify wl_compositor v6 preferred_buffer_scale.
    mkdir -p "$RT/cfg/Biome"
    printf '[Outputs]\nHEADLESS-1\\scale=2\n' > "$RT/cfg/Biome/Biome.conf"
    start_biome 1

    "$CLIENT" globals > "$RT/client-trusted.log" || fail "trusted globals failed"
    grep -Eq "^global [0-9]+ wl_compositor 6$" "$RT/client-trusted.log" || fail "wl_compositor not v6"
    grep -Eq "^global [0-9]+ wp_color_representation_manager_v1 1$" "$RT/client-trusted.log" ||
        fail "color-representation-v1 missing for trusted client"

    client secctx sec-ctx "$RT/sandbox.sock"
    wait_for "$RT/client-secctx.log" "^listening$" || fail "sec-ctx listener not ready"
    WAYLAND_DISPLAY=sandbox.sock "$CLIENT" globals > "$RT/client-sandboxed.log" || fail "sandboxed globals failed"
    grep -Eq "^global [0-9]+ wl_compositor 6$" "$RT/client-sandboxed.log" || fail "sandboxed wl_compositor not v6"
    grep -Eq "^global [0-9]+ wp_color_representation_manager_v1 1$" "$RT/client-sandboxed.log" ||
        fail "color-representation-v1 withheld from sandboxed client"

    client cr color-repr hold
    wait_for "$RT/client-cr.log" "^compositor version=6$" || fail "client did not see wl_compositor v6"
    wait_for "$RT/client-cr.log" "^color-repr version=1$" || fail "client did not see color-representation v1"
    wait_for "$RT/client-cr.log" "^color-repr supported alpha=0$" || fail "PREMULTIPLIED_ELECTRICAL not advertised"
    wait_for "$RT/client-cr.log" "^color-repr supported coeffs=1 range=1$" || fail "IDENTITY/FULL not advertised"
    wait_for "$RT/client-cr.log" "^preferred-buffer-scale 2$" || fail "wl_surface.preferred_buffer_scale 2 not received"
    wait_for "$RT/client-cr.log" "^color-repr committed$" || fail "color-representation surface commit failed"

    stop_biome
    ;;
activation-urgent)
    # Unknown, empty, replayed, and wlroots-rejected activation tokens mark the
    # target toplevel urgent without stealing focus, while valid fresh tokens
    # still activate normally and clear urgency.
    start_biome 1

    mkfifo "$RT/wina.in" "$RT/winb.in"
    exec 3<>"$RT/wina.in"
    exec 4<>"$RT/winb.in"
    "$CLIENT" activate-win a < "$RT/wina.in" > "$RT/client-wina.log" 2>&1 &
    CLIENT_PIDS+=($!)
    wait_for "$RT/client-wina.log" "^ready$" || fail "wina not ready"
    wait_for "$RT/client-wina.log" "^enter window$" || fail "wina not focused"

    # Focused window with unknown token must not become urgent.
    printf 'activate bogus-focused-token\n' >&3
    wait_for "$RT/client-wina.log" "^activated bogus-focused-token$" || fail "wina focused activate failed"
    "$CLIENT" workspaces - > "$RT/client-ws1.log" || fail "ws query 1 failed"
    grep -qx "workspace id=0 name=1 active" "$RT/client-ws1.log" || fail "focused window became urgent"

    # Map winb so wina loses focus.
    "$CLIENT" activate-win b < "$RT/winb.in" > "$RT/client-winb.log" 2>&1 &
    CLIENT_PIDS+=($!)
    wait_for "$RT/client-winb.log" "^ready$" || fail "winb not ready"
    wait_for "$RT/client-winb.log" "^enter window$" || fail "winb not focused"
    wait_for "$RT/client-wina.log" "^leave window$" || fail "wina did not lose focus"

    # Unknown token on unfocused wina marks workspace 0 urgent without stealing focus.
    printf 'activate bogus-unknown-token\n' >&3
    wait_for "$RT/client-wina.log" "^activated bogus-unknown-token$" || fail "wina bogus activate failed"
    "$CLIENT" workspaces - > "$RT/client-ws2.log" || fail "ws query 2 failed"
    grep -qx "workspace id=0 name=1 active urgent" "$RT/client-ws2.log" || fail "unknown token did not mark urgent"
    [ "$(grep -cx "enter window" "$RT/client-wina.log")" -eq 1 ] || fail "unknown token stole focus"

    # Valid fresh token from focused winb still honors activation on wina and clears urgency.
    touch "$RT/key-30"
    wait_for "$RT/client-winb.log" "^key 30$" || fail "winb did not receive key"
    printf 'token-fresh\n' >&4
    wait_for "$RT/client-winb.log" "^token-fresh " || fail "winb did not mint fresh token"
    fresh_tok=$(sed -n 's/^token-fresh //p' "$RT/client-winb.log" | tail -1)
    printf 'activate %s\n' "$fresh_tok" >&3
    wait_for "$RT/client-wina.log" "^activated $fresh_tok$" || fail "wina fresh activate failed"
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -cx "enter window" "$RT/client-wina.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "fresh token did not focus wina"
        sleep 0.05
    done
    "$CLIENT" workspaces - > "$RT/client-ws3.log" || fail "ws query 3 failed"
    grep -qx "workspace id=0 name=1 active" "$RT/client-ws3.log" || fail "focusing wina did not clear urgency"

    # Replaying the already-consumed token on unfocused winb marks urgent without stealing focus.
    printf 'activate %s\n' "$fresh_tok" >&4
    wait_for "$RT/client-winb.log" "^activated $fresh_tok$" || fail "winb replay activate failed"
    "$CLIENT" workspaces - > "$RT/client-ws4.log" || fail "ws query 4 failed"
    grep -qx "workspace id=0 name=1 active urgent" "$RT/client-ws4.log" || fail "replayed token did not mark urgent"
    [ "$(grep -cx "enter window" "$RT/client-winb.log")" -eq 1 ] || fail "replayed token stole focus"

    # Honor a fresh token from wina to refocus winb and clear urgency.
    touch "$RT/key-30"
    wait_for "$RT/client-wina.log" "^key 30$" || fail "wina did not receive key"
    printf 'token-fresh\n' >&3
    wait_for "$RT/client-wina.log" "^token-fresh " || fail "wina did not mint fresh token"
    fresh_tok2=$(sed -n 's/^token-fresh //p' "$RT/client-wina.log" | tail -1)
    printf 'activate %s\n' "$fresh_tok2" >&4
    wait_for "$RT/client-winb.log" "^activated $fresh_tok2$" || fail "winb fresh activate failed"
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -cx "enter window" "$RT/client-winb.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "fresh token did not focus winb"
        sleep 0.05
    done
    "$CLIENT" workspaces - > "$RT/client-ws5.log" || fail "ws query 5 failed"
    grep -qx "workspace id=0 name=1 active" "$RT/client-ws5.log" || fail "focusing winb did not clear urgency"

    # wlroots-rejected token (invalid serial from unfocused wina) marks urgent without stealing focus.
    printf 'token-bad\n' >&3
    wait_for "$RT/client-wina.log" "^token-bad " || fail "wina did not get rejected token"
    bad_tok=$(sed -n 's/^token-bad //p' "$RT/client-wina.log" | tail -1)
    printf 'activate %s\n' "$bad_tok" >&3
    wait_for "$RT/client-wina.log" "^activated $bad_tok$" || fail "wina bad activate failed"
    "$CLIENT" workspaces - > "$RT/client-ws6.log" || fail "ws query 6 failed"
    grep -qx "workspace id=0 name=1 active urgent" "$RT/client-ws6.log" || fail "wlroots-rejected token did not mark urgent"
    [ "$(grep -cx "enter window" "$RT/client-wina.log")" -eq 2 ] || fail "wlroots-rejected token stole focus"

    # Clear urgency once more and verify empty token string also marks urgent.
    touch "$RT/key-30"
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -cx "key 30" "$RT/client-winb.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "winb did not receive second key"
        sleep 0.05
    done
    printf 'token-fresh\n' >&4
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -c "^token-fresh " "$RT/client-winb.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "winb did not mint second fresh token"
        sleep 0.05
    done
    fresh_tok3=$(sed -n 's/^token-fresh //p' "$RT/client-winb.log" | tail -1)
    printf 'activate %s\n' "$fresh_tok3" >&3
    wait_for "$RT/client-wina.log" "^activated $fresh_tok3$" || fail "wina third fresh activate failed"
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -cx "enter window" "$RT/client-wina.log")" -lt 3 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "third fresh token did not focus wina"
        sleep 0.05
    done
    "$CLIENT" workspaces - > "$RT/client-ws7.log" || fail "ws query 7 failed"
    grep -qx "workspace id=0 name=1 active" "$RT/client-ws7.log" || fail "third focus did not clear urgency"

    printf 'activate-empty\n' >&4
    wait_for "$RT/client-winb.log" "^activated-empty$" || fail "winb empty activate failed"
    "$CLIENT" workspaces - > "$RT/client-ws8.log" || fail "ws query 8 failed"
    grep -qx "workspace id=0 name=1 active urgent" "$RT/client-ws8.log" || fail "empty token did not mark urgent"
    [ "$(grep -cx "enter window" "$RT/client-winb.log")" -eq 2 ] || fail "empty token stole focus"

    printf 'quit\n' >&3
    printf 'quit\n' >&4
    exec 3>&- 4>&-
    stop_biome
    ;;
switcher)
    # Alt+Tab starts from the focused window; Esc cancels without changing focus.
    start_biome 1
    client a win a
    wait_for "$RT/client-a.log" "^enter window$" || fail "window a not focused"
    client b win b
    wait_for "$RT/client-b.log" "^enter window$" || fail "window b not focused"
    wait_for "$RT/client-a.log" "^leave window$" || fail "window a kept focus"

    "$CLIENT" vchord alt-tab > "$RT/client-vchord1.log" || fail "vchord alt-tab failed"
    for i in $(seq 100); do [ "$(grep -cx 'enter window' "$RT/client-a.log")" -ge 2 ] && break; sleep 0.05; done
    [ "$(grep -cx 'enter window' "$RT/client-a.log")" -ge 2 ] || fail "Alt+Tab did not focus the previous window"

    "$CLIENT" vchord alt-tab-esc > "$RT/client-vchord2.log" || fail "vchord alt-tab-esc failed"
    sleep 0.3
    [ "$(grep -cx 'enter window' "$RT/client-b.log")" -eq 1 ] || fail "Esc did not cancel the switcher"
    grep -qx "key 1" "$RT/client-a.log" && fail "Esc leaked to the focused window"

    "$CLIENT" vchord alt-tab > "$RT/client-vchord3.log" || fail "vchord alt-tab 2 failed"
    for i in $(seq 100); do [ "$(grep -cx 'enter window' "$RT/client-b.log")" -ge 2 ] && break; sleep 0.05; done
    [ "$(grep -cx 'enter window' "$RT/client-b.log")" -ge 2 ] || fail "Alt+Tab after cancel did not switch back"
    stop_biome
    ;;
switcher-held-tab)
    # Swallowed keys must stay out of wl_keyboard.enter and swallow repeats +
    # release even across focus changes, built-in workspace switches, and
    # landing on a shortcuts-inhibiting surface.
    start_biome 1
    client a win a
    wait_for "$RT/client-a.log" "^enter window$" || fail "window a not focused"
    client b win b
    wait_for "$RT/client-b.log" "^enter window$" || fail "window b not focused"
    wait_for "$RT/client-a.log" "^leave window$" || fail "window a kept focus"

    "$CLIENT" vchord alt-tab-quick > "$RT/client-vchord1.log" || fail "vchord alt-tab-quick failed"
    for i in $(seq 100); do [ "$(grep -cx 'enter window' "$RT/client-a.log")" -ge 2 ] && break; sleep 0.05; done
    [ "$(grep -cx 'enter window' "$RT/client-a.log")" -ge 2 ] || fail "Alt+Tab did not focus the previous window"
    sleep 0.3
    grep -q "^enter-key " "$RT/client-a.log" && fail "swallowed Tab reported as held on focus enter"
    grep -qx "key 15" "$RT/client-a.log" && fail "swallowed Tab press/repeat reached the window"
    grep -qx "key-up 15" "$RT/client-a.log" && fail "swallowed Tab release reached the window"
    grep -qx "key 15" "$RT/client-b.log" && fail "swallowed Tab press reached the old window"
    grep -qx "key-up 15" "$RT/client-b.log" && fail "swallowed Tab release reached the old window"

    # Built-in workspace switch (Ctrl+Alt+2) onto a workspace with a window:
    # KEY_2 (3) is still down during focus_toplevel() and must not leak.
    "$CLIENT" workspaces 1 > "$RT/client-ws1.log" || fail "switch to workspace 1 failed"
    client c win c
    wait_for "$RT/client-c.log" "^enter window$" || fail "window c not focused on ws 1"
    "$CLIENT" workspaces 0 > "$RT/client-ws2.log" || fail "switch back to workspace 0 failed"
    wait_for "$RT/client-c.log" "^leave window$" || fail "window c kept focus"
    "$CLIENT" vchord ctrl-alt-2 > "$RT/client-vchord2.log" || fail "vchord ctrl-alt-2 failed"
    for i in $(seq 100); do [ "$(grep -cx 'enter window' "$RT/client-c.log")" -ge 2 ] && break; sleep 0.05; done
    [ "$(grep -cx 'enter window' "$RT/client-c.log")" -ge 2 ] || fail "Ctrl+Alt+2 did not focus window c"
    sleep 0.3
    grep -q "^enter-key " "$RT/client-c.log" && fail "swallowed Ctrl+Alt+2 reported as held on focus enter"
    grep -qx "key 3" "$RT/client-c.log" && fail "swallowed Ctrl+Alt+2 press reached window c"
    grep -qx "key-up 3" "$RT/client-c.log" && fail "swallowed Ctrl+Alt+2 release reached window c"

    # Quick Alt+Tab landing on a window with an active shortcuts inhibitor:
    # post-Alt-up Tab repeat must still be swallowed despite shortcuts_suppressed().
    client d win d inhibit
    wait_for "$RT/client-d.log" "^inhibitor active$" || fail "window d inhibitor not active"
    client e win e
    wait_for "$RT/client-e.log" "^enter window$" || fail "window e not focused"
    wait_for "$RT/client-d.log" "^leave window$" || fail "window d kept focus"
    "$CLIENT" vchord alt-tab-quick > "$RT/client-vchord3.log" || fail "vchord alt-tab-quick onto inhibitor failed"
    for i in $(seq 100); do [ "$(grep -cx 'enter window' "$RT/client-d.log")" -ge 2 ] && break; sleep 0.05; done
    [ "$(grep -cx 'enter window' "$RT/client-d.log")" -ge 2 ] || fail "Alt+Tab did not focus inhibiting window d"
    sleep 0.3
    grep -q "^enter-key " "$RT/client-d.log" && fail "swallowed Tab reported as held on inhibiting window"
    grep -qx "key 15" "$RT/client-d.log" && fail "swallowed Tab repeat leaked to inhibiting window"
    grep -qx "key-up 15" "$RT/client-d.log" && fail "swallowed Tab release leaked to inhibiting window"
    stop_biome
    ;;
shared-locks)
    # Caps Lock toggled on one physical keyboard carries over to the other.
    start_biome 1
    client win win a
    wait_for "$RT/client-win.log" "^enter window$" || fail "window not focused"
    touch "$RT/key-58"
    wait_for "$RT/client-win.log" "^mods locked 2$" || fail "Caps Lock not locked"
    touch "$RT/kb2-key-30"
    for i in $(seq 100); do [ "$(grep -cx 'key 30' "$RT/client-win.log")" -ge 1 ] && break; sleep 0.05; done
    [ "$(grep '^mods locked' "$RT/client-win.log" | tail -1)" = "mods locked 2" ] ||
        fail "Caps Lock not shared with second keyboard"
    touch "$RT/kb2-key-58"
    touch "$RT/key-30"
    for i in $(seq 100); do [ "$(grep -cx 'key 30' "$RT/client-win.log")" -ge 2 ] && break; sleep 0.05; done
    [ "$(grep -cx 'key 30' "$RT/client-win.log")" -ge 2 ] || fail "second key not delivered"
    [ "$(grep '^mods locked' "$RT/client-win.log" | tail -1)" = "mods locked 0" ] ||
        fail "Caps Lock release not shared back to first keyboard"
    stop_biome
    ;;
global-shortcuts)
    # org.freedesktop.impl.portal.GlobalShortcuts: wire signatures, properties,
    # bind policy, collisions, Close, caller-disconnect cleanup, and live signals.
    PORTAL="$(dirname "$CLIENT")/biome_portal_test"
    start_biome 1
    "$PORTAL" suite > "$RT/client-portal-suite.log" 2>&1 || fail "portal suite failed"
    grep -qx "portal-suite-ok" "$RT/client-portal-suite.log" || fail "portal suite incomplete"

    client win win a
    wait_for "$RT/client-win.log" "^enter window$" || fail "window not focused"
    "$PORTAL" watch > "$RT/client-portal-watch.log" 2>&1 &
    CLIENT_PIDS+=($!)
    wait_for "$RT/client-portal-watch.log" "^ready$" || fail "portal watcher not ready"

    "$CLIENT" vchord ctrl-alt-k > "$RT/client-vchord1.log" || fail "vchord ctrl-alt-k failed"
    wait_for "$RT/client-portal-watch.log" "^activated /s/watch chord token=yes$" ||
        fail "CTRL+ALT+k did not emit Activated with activation_token"
    wait_for "$RT/client-portal-watch.log" "^deactivated /s/watch chord$" ||
        fail "CTRL+ALT+k did not emit Deactivated"
    grep -qx "key 37" "$RT/client-win.log" && fail "bound shortcut key leaked to focused window"

    "$CLIENT" vchord logo-tap > "$RT/client-vchord2.log" || fail "vchord logo-tap failed"
    wait_for "$RT/client-portal-watch.log" "^activated /s/watch tap token=yes$" ||
        fail "bare LOGO tap did not emit Activated with activation_token"
    wait_for "$RT/client-portal-watch.log" "^deactivated /s/watch tap$" ||
        fail "bare LOGO tap did not emit Deactivated"

    stop_biome
    ;;
wm-hotkeys)
    # Built-in window actions, live [Keybindings] reload, and Super+drag.
    PORTAL="$(dirname "$CLIENT")/biome_portal_test"
    WIN=$RT/client-win.log
    chord() { "$CLIENT" vchord "$1" > "$RT/client-vchord.log" || fail "vchord $1 failed"; }
    # Decoration sizes vary by theme, so sizes are matched loosely.
    last_size() { sed -n 's/^toplevel-size //p' "$WIN" | tail -1; }
    wait_size() {
        local i
        for i in $(seq 60); do [[ "$(last_size)" =~ ^$1$ ]] && return; sleep 0.05; done
        fail "$2: size is $(last_size), expected $1"
    }
    start_biome 1
    client win win a ssd
    wait_for "$WIN" "^enter window$" || fail "window not focused"

    chord logo-left
    wait_size '6[0-9][0-9]x[67][0-9][0-9]' "snap left"
    chord logo-up
    wait_size '12[0-9][0-9]x[67][0-9][0-9]' "maximize"
    chord logo-down
    wait_size '400x300' "restore"
    grep -Eq '^key 10[3568]$' "$WIN" && fail "a bound key leaked to the window"

    # Alt+Space opens the modal window menu; again closes it.
    chord alt-space
    "$CLIENT" vkey 30 > /dev/null || fail "vkey failed"
    grep -qx "key 30" "$WIN" && fail "window menu did not open"
    chord alt-space
    "$CLIENT" vkey 30 > /dev/null || fail "vkey failed"
    wait_for "$WIN" "^key 30$" || fail "window menu did not close"

    # Super+drag never reaches the window and isn't a Super tap.
    "$PORTAL" watch > "$RT/client-portal-watch.log" 2>&1 &
    CLIENT_PIDS+=($!)
    wait_for "$RT/client-portal-watch.log" "^ready$" || fail "portal watcher not ready"
    "$CLIENT" super-drag right || fail "super-drag right failed"
    wait_size '500x350' "super+right-drag resize"
    "$CLIENT" super-drag left || fail "super-drag left failed"
    grep -q "^pointer-button" "$WIN" && fail "Super+drag button leaked to the window"
    grep -q "activated /s/watch tap" "$RT/client-portal-watch.log" && fail "Super+drag fired the Super tap"
    chord logo-tap
    wait_for "$RT/client-portal-watch.log" "^activated /s/watch tap" || fail "Super tap broken after a drag"

    # With a panel focused no window is active: the key goes to the panel.
    client top layer top exclusive
    TOP_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-top.log" "^enter HEADLESS-1$" || fail "panel did not get focus"
    chord alt-f4
    wait_for "$RT/client-top.log" "^key 62$" || fail "Alt+F4 not forwarded to the panel"
    grep -q "toplevel-close" "$WIN" && fail "Alt+F4 closed the window behind a focused panel"
    kill "$TOP_PID"; wait "$TOP_PID" 2>/dev/null
    for i in $(seq 100); do [ "$(grep -cx 'enter window' "$WIN")" -ge 2 ] && break; sleep 0.05; done

    # Rebinding applies live.
    mkdir -p "$XDG_CONFIG_HOME/Biome"
    printf '[Keybindings]\nsnap-left=\nclose=LOGO+left\n' > "$XDG_CONFIG_HOME/Biome/Biome.conf"
    sleep 1
    chord alt-f4
    wait_for "$WIN" "^key 62$" || fail "unbound Alt+F4 not forwarded"
    grep -q "toplevel-close" "$WIN" && fail "Alt+F4 still closes after rebinding"
    chord logo-left
    wait_for "$WIN" "^toplevel-close$" || fail "rebound close did not run"
    stop_biome
    ;;
supervise-recovery)
    # Direct (unsupervised) runs must explicitly unset QT_WAYLAND_RECONNECT.
    QT_WAYLAND_RECONNECT=1 WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=pixman \
        WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" -s "printf 'reconnect=%s\n' \"\$QT_WAYLAND_RECONNECT\" > '$RT/direct-env'; exit 0" \
        > "$RT/biome-direct.log" 2>&1 || fail "direct biome run failed"
    grep -qx "reconnect=" "$RT/direct-env" || fail "direct biome did not unset QT_WAYLAND_RECONNECT"

    # Supervised run: sibling -s launches once, survives compositor crashes,
    # socket stays open on the same WAYLAND_DISPLAY, and crash marker coalesces.
    mkfifo "$RT/session.ctl"
    cat > "$RT/session.sh" <<EOF
#!/bin/sh
echo "started" >> "$RT/session.log"
printf 'pid=%s display=%s reconnect=%s\n' "\$\$" "\$WAYLAND_DISPLAY" "\$QT_WAYLAND_RECONNECT" > "$RT/session.info"
read code < "$RT/session.ctl"
exit "\${code:-0}"
EOF
    chmod +x "$RT/session.sh"

    start_biome 1 --supervise -s "$RT/session.sh"
    wait_for "$RT/session.info" "^pid=" || fail "sibling -s command did not start"

    [ "$(cat "/proc/$BIOME_PID/comm")" = "biome-supervise" ] || fail "supervisor comm was not biome-supervise"
    grep -q "display=$WAYLAND_DISPLAY reconnect=1" "$RT/session.info" ||
        fail "session env missing WAYLAND_DISPLAY or QT_WAYLAND_RECONNECT=1"
    SESS_PID=$(sed -n 's/^pid=\([0-9]*\).*/\1/p' "$RT/session.info")

    find_child_biome() {
        local p
        for p in /proc/[0-9]*; do
            local pid=${p#/proc/}
            [ -r "$p/comm" ] && [ -r "$p/stat" ] || continue
            [ "$(cat "$p/comm" 2>/dev/null)" = "biome" ] || continue
            local ppid=$(awk -F')' '{print $NF}' "$p/stat" 2>/dev/null | awk '{print $2}')
            if [ "$ppid" = "$BIOME_PID" ]; then
                echo "$pid"
                return 0
            fi
        done
        return 1
    }

    CHILD1=$(find_child_biome) || fail "could not find biome compositor child"
    [ "$CHILD1" != "$BIOME_PID" ] || fail "child pid matched supervisor"

    client win1 win a
    wait_for "$RT/client-win1.log" "^ready$" || fail "initial window did not map"

    # Crash #1 (SIGSEGV): Biome restarts on same socket while -s stays alive.
    kill -SEGV "$CHILD1"
    deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
    while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after SIGSEGV"
        sleep 0.05
    done
    CHILD2=$(find_child_biome) || fail "no biome child after restart 1"
    [ "$CHILD2" != "$CHILD1" ] || fail "biome pid did not change after restart 1"
    kill -0 "$SESS_PID" 2>/dev/null || fail "sibling -s died when biome crashed"
    [ "$(grep -cx "started" "$RT/session.log")" -eq 1 ] || fail "sibling -s was relaunched on crash"

    MARKER="$RT/biome-crash-incident"
    [ -f "$MARKER" ] || fail "crash incident marker missing"
    [ "$(stat -c %a "$MARKER")" = "600" ] || fail "crash incident marker mode was not 600"
    grep -qx "signal=11" "$MARKER" || fail "marker missing signal=11"
    grep -qx "exit_status=-1" "$MARKER" || fail "marker missing exit_status=-1"
    grep -qx "count=1" "$MARKER" || fail "marker missing count=1"

    client win2 win b
    wait_for "$RT/client-win2.log" "^ready$" || fail "client could not connect after restart 1"

    # Crash #2 (SIGABRT) before claiming marker: count coalesces to 2.
    kill -ABRT "$CHILD2"
    deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
    while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt 3 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after SIGABRT"
        sleep 0.05
    done
    grep -qx "signal=6" "$MARKER" || fail "coalesced marker missing signal=6"
    grep -qx "count=2" "$MARKER" || fail "coalesced marker missing count=2"
    mv "$MARKER" "$RT/biome-crash-incident.claimed" || fail "atomic rename claim failed"

    # Normal logout (-s exits 9): supervisor terminates Biome cleanly and exits 9.
    printf '9\n' > "$RT/session.ctl"
    for i in $(seq 100); do kill -0 "$BIOME_PID" 2>/dev/null || break; sleep 0.1; done
    wait "$BIOME_PID"
    status=$?
    BIOME_PID=
    [ "$status" = 9 ] || fail "supervisor exited with $status, expected 9"
    [ ! -e "$RT/$WAYLAND_DISPLAY" ] || fail "Wayland socket was not unlinked on exit"
    [ ! -e "$RT/$WAYLAND_DISPLAY.lock" ] || fail "Wayland lockfile was not unlinked on exit"
    ;;
supervise-lock-recovery)
    # Crashing while locked must restart pre-locked (black cover, no focus/capture
    # leaks) until a lock client takes over and unlocks; crashing after unlock
    # must restart unlocked.
    start_biome 1 --supervise

    find_child_biome() {
        local p
        for p in /proc/[0-9]*; do
            local pid=${p#/proc/}
            [ -r "$p/comm" ] && [ -r "$p/stat" ] || continue
            [ "$(cat "$p/comm" 2>/dev/null)" = "biome" ] || continue
            local ppid=$(awk -F')' '{print $NF}' "$p/stat" 2>/dev/null | awk '{print $2}')
            if [ "$ppid" = "$BIOME_PID" ]; then
                echo "$pid"
                return 0
            fi
        done
        return 1
    }

    client win1 win a
    wait_for "$RT/client-win1.log" "^enter window$" || fail "win1 not focused"
    client lock1 lock
    wait_for "$RT/client-lock1.log" "^locked$" || fail "lock1 not locked"

    CHILD1=$(find_child_biome) || fail "could not find biome child 1"
    kill -9 "$CHILD1"
    deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
    while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after SIGKILL while locked"
        sleep 0.05
    done
    grep -q "Session lock pre-engaged from supervisor lock-state" "$RT/biome.log" ||
        fail "restarted biome did not pre-engage session lock"

    # Normal window + capture connected while pre-locked must get neither focus nor capture.
    client win2 win b
    wait_for "$RT/client-win2.log" "^ready$" || fail "win2 did not map"
    mkfifo "$RT/cap.in"
    exec 3<>"$RT/cap.in"
    "$CLIENT" capture < "$RT/cap.in" > "$RT/client-cap.log" 2>&1 &
    CLIENT_PIDS+=($!)
    wait_for "$RT/client-cap.log" "^toplevel-ready$" || fail "capture did not see win2"
    printf 'start prelocked\n' >&3
    wait_for "$RT/client-cap.log" "^capture prelocked stopped$" || fail "capture was not blocked while pre-locked"
    touch "$RT/key-30"
    sleep 0.2
    grep -q "^enter window$" "$RT/client-win2.log" && fail "win2 got keyboard focus while pre-locked"
    grep -q "^key 30$" "$RT/client-win2.log" && fail "win2 received key while pre-locked"

    # Replacement locker claims the pre-engaged lock and unlocks normally.
    client lock2 lock
    LOCK2_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-lock2.log" "^locked$" || fail "replacement locker could not claim pre-engaged lock"
    kill -USR1 "$LOCK2_PID"
    wait_for "$RT/client-lock2.log" "^unlocked$" || fail "replacement locker did not unlock"
    wait_for "$RT/client-win2.log" "^enter window$" || fail "win2 did not gain focus after unlock"
    printf 'quit\n' >&3
    exec 3>&-

    # Crashing AFTER unlock must restart unlocked (memfd cleared to 0).
    CHILD2=$(find_child_biome) || fail "could not find biome child 2"
    kill -SEGV "$CHILD2"
    deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
    while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt 3 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after unlocked crash"
        sleep 0.05
    done
    [ "$(grep -c "Session lock pre-engaged from supervisor lock-state" "$RT/biome.log")" -eq 1 ] ||
        fail "biome pre-engaged lock after an unlocked crash"
    client win3 win c
    wait_for "$RT/client-win3.log" "^enter window$" || fail "win3 did not get focus after unlocked restart"

    stop_biome
    ;;
supervise-limits-and-orphans)
    # 1. Non-restartable fatal exit (bad backend / bad lock-state fd) ends immediately.
    WLR_BACKENDS=nonexistent \
        WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" --supervise > "$RT/fatal.log" 2>&1
    fatal_status=$?
    [ "$fatal_status" = 78 ] || fail "expected fatal exit 78 for bad backend, got $fatal_status"
    grep -q "non-restartable fatal status 78" "$RT/fatal.log" || fail "supervisor did not log non-restartable fatal exit"

    "$BIOME" --socket-fd=99 --display-name=wayland-0 --lock-state-fd=98 > "$RT/badfd.log" 2>&1
    badfd_status=$?
    [ "$badfd_status" = 78 ] || fail "expected fatal exit 78 for bad lock-state fd, got $badfd_status"

    # 2. 3 crashes in 60 s triggers crash-loop cap and reaps orphans (SIGTERM + SIGKILL).
    cat > "$RT/orphan_session.sh" <<EOF
#!/bin/sh
sleep 300 &
P1=\$!
sh -c 'trap "" TERM; sleep 300' &
P2=\$!
printf '%s %s\n' "\$P1" "\$P2" > "$RT/orphans.pids"
exec sleep 300
EOF
    chmod +x "$RT/orphan_session.sh"

    start_biome 1 --supervise -s "$RT/orphan_session.sh"
    wait_for "$RT/orphans.pids" "^[0-9]+ [0-9]+$" || fail "orphan grandchildren did not start"
    read -r ORPHAN1 ORPHAN2 < "$RT/orphans.pids"
    kill -0 "$ORPHAN1" 2>/dev/null || fail "orphan1 not running"
    kill -0 "$ORPHAN2" 2>/dev/null || fail "orphan2 not running"

    find_child_biome() {
        local p
        for p in /proc/[0-9]*; do
            local pid=${p#/proc/}
            [ -r "$p/comm" ] && [ -r "$p/stat" ] || continue
            [ "$(cat "$p/comm" 2>/dev/null)" = "biome" ] || continue
            local ppid=$(awk -F')' '{print $NF}' "$p/stat" 2>/dev/null | awk '{print $2}')
            if [ "$ppid" = "$BIOME_PID" ]; then
                echo "$pid"
                return 0
            fi
        done
        return 1
    }

    for n in 1 2 3; do
        CHILD=$(find_child_biome) || fail "could not find biome child for crash $n"
        kill -9 "$CHILD"
        if [ "$n" -lt 3 ]; then
            deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
            while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt $((n + 1)) ]; do
                [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after crash $n"
                sleep 0.05
            done
        fi
    done

    for i in $(seq 120); do kill -0 "$BIOME_PID" 2>/dev/null || break; sleep 0.1; done
    wait "$BIOME_PID"
    loop_status=$?
    BIOME_PID=
    [ "$loop_status" = 1 ] || fail "expected exit 1 on crash-loop cap, got $loop_status"
    grep -q "Crash-loop limit reached" "$RT/biome.log" || fail "crash-loop limit message missing"
    kill -0 "$ORPHAN1" 2>/dev/null && fail "normal orphan $ORPHAN1 survived session end"
    kill -0 "$ORPHAN2" 2>/dev/null && fail "stubborn SIGTERM-ignoring orphan $ORPHAN2 survived session end"
    [ ! -e "$RT/$WAYLAND_DISPLAY" ] || fail "socket left behind after crash-loop exit"
    [ ! -e "$RT/$WAYLAND_DISPLAY.lock" ] || fail "lockfile left behind after crash-loop exit"
    ;;
frame-pacing)
    # Mixed-refresh outputs (60 Hz + 120 Hz), late-latched frame delivery,
    # predicted-present layer-shell fades, and DPMS power-cycle reset.
    mkdir -p "$RT/cfg/Biome"
    cat > "$RT/cfg/Biome/Biome.conf" <<'EOF'
[Outputs]
HEADLESS-1\mode=800x600@60
HEADLESS-2\mode=800x600@120

[LayerShell]
fadingNamespaces=panel
EOF
    start_biome 2

    "$CLIENT" frame-pump 8 > "$RT/client-pump1.log" || fail "frame-pump 1 failed"
    grep -qx "frame-pump done 8" "$RT/client-pump1.log" || fail "frame-pump 1 did not finish"

    # Map and unmap a fading layer surface to exercise fade-in/out predicted-present ticks.
    client panel panel
    PANEL_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-panel.log" "^ready$" || fail "fading panel not ready"
    sleep 0.3
    kill "$PANEL_PID" 2>/dev/null
    wait "$PANEL_PID" 2>/dev/null || true
    sleep 0.3

    # DPMS off/on resets per-output frame pacing cleanly without wedging future frames.
    "$CLIENT" power off || fail "power off failed"
    "$CLIENT" power on || fail "power on failed"
    "$CLIENT" frame-pump 3 > "$RT/client-pump2.log" || fail "frame-pump 2 failed after power cycle"
    grep -qx "frame-pump done 3" "$RT/client-pump2.log" || fail "frame-pump 2 did not finish"

    stop_biome
    ;;
commit-fence)
    # Slow-app explicit-sync commit fence gating: unsignaled acquire fence holds
    # that surface's commit without stalling other windows, preserves strict FIFO
    # across pipelined out-of-order signals, and cleans up on surface destroy.
    drm_node=
    for n in /dev/dri/renderD*; do
        if [ -r "$n" ] && [ -w "$n" ]; then
            drm_node=$n
            break
        fi
    done
    if [ -z "$drm_node" ]; then
        echo "NOTE: no writable /dev/dri/renderD* node; skipping GPU commit-fence check"
    else
        LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=gles2 \
            WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
        BIOME_PID=$!
        wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "gles2 biome did not start"
        export WAYLAND_DISPLAY=$(sed -n 's/.*Running Biome on WAYLAND_DISPLAY=//p' "$RT/biome.log" | head -1)
        grep -q "Explicit sync (linux-drm-syncobj-v1) enabled" "$RT/biome.log" ||
            fail "explicit sync not enabled on gles2"

        mkfifo "$RT/slow.in"
        exec 3<>"$RT/slow.in"
        "$CLIENT" fence-gate "$drm_node" < "$RT/slow.in" > "$RT/client-slow.log" 2>&1 &
        CLIENT_PIDS+=($!)
        wait_for "$RT/client-slow.log" "^fence-ready$" || fail "slow client did not become ready"

        # 1. Commit 1 (pre-signaled) maps and presents normally.
        printf 'commit 1 1 signal\nwait-frame\n' >&3
        wait_for "$RT/client-slow.log" "^frame-done$" || fail "slow client commit 1 not presented"

        # 2. Commit 2 (unsignaled acquire point 2) stays gated while another window pumps 5 frames.
        printf 'commit 2 2\ncheck-not-done\ncheck-rel-unsignaled 1\n' >&3
        wait_for "$RT/client-slow.log" "^committed 2$" || fail "commit 2 not sent"
        wait_for "$RT/client-slow.log" "^still-pending$" || fail "commit 2 was not gated"
        wait_for "$RT/client-slow.log" "^rel-unsignaled 1$" || fail "commit 1 released prematurely"

        "$CLIENT" frame-pump 5 > "$RT/client-fast.log" || fail "fast client stalled behind slow fence"
        grep -qx "frame-pump done 5" "$RT/client-fast.log" || fail "fast client did not present 5 frames"

        # Slow client must still be gated after fast client finished all 5 frames.
        printf 'check-not-done\ncheck-rel-unsignaled 1\n' >&3
        deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
        while [ "$(grep -cx "still-pending" "$RT/client-slow.log")" -lt 2 ]; do
            [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "commit 2 unlocked prematurely"
            sleep 0.05
        done
        grep -qx "unexpected-frame-done" "$RT/client-slow.log" && fail "commit 2 fired frame_done while unsignaled"
        grep -q "^rel-premature" "$RT/client-slow.log" && fail "release 1 signaled while commit 2 unsignaled"

        # Signaling acquire point 2 unblocks commit 2 and releases commit 1.
        printf 'signal 2\nwait-frame\nwait-rel 1\n' >&3
        wait_for "$RT/client-slow.log" "^rel-signaled 1$" || fail "commit 2 did not unlock on acquire signal"

        # 3. Pipelined out-of-order signaling across independent timelines must preserve FIFO.
        printf 'commit 3 3\ncommit2 1 4\nsignal2 1\ncheck-not-done\ncheck-rel-unsignaled 2\n' >&3
        wait_for "$RT/client-slow.log" "^signaled2 1$" || fail "signal2 1 failed"
        wait_for "$RT/client-slow.log" "^rel-unsignaled 2$" || fail "out-of-order signal2 bypassed commit 3"

        printf 'signal 3\nwait-frame\nwait-rel 2\nwait-rel 3\n' >&3
        wait_for "$RT/client-slow.log" "^rel-signaled 3$" || fail "pipelined commits 3+4 did not drain after signal 3"

        printf 'quit\n' >&3
        exec 3>&-
        wait_for "$RT/client-slow.log" "^fence-quit$" || fail "slow client did not quit cleanly"

        # 4. Destroying a surface while gated on an unsignaled fence must clean up safely.
        mkfifo "$RT/drop.in"
        exec 4<>"$RT/drop.in"
        "$CLIENT" fence-gate "$drm_node" < "$RT/drop.in" > "$RT/client-drop.log" 2>&1 &
        CLIENT_PIDS+=($!)
        wait_for "$RT/client-drop.log" "^fence-ready$" || fail "drop client not ready"
        printf 'commit 1 1\nquit\n' >&4
        exec 4>&-
        wait_for "$RT/client-drop.log" "^fence-quit$" || fail "drop client did not quit"

        "$CLIENT" frame-pump 2 > "$RT/client-post.log" || fail "biome unhealthy after gated surface destroy"
        grep -qx "frame-pump done 2" "$RT/client-post.log" || fail "post-destroy frame-pump failed"
        stop_biome
    fi
    ;;
vulkan-renderer)
    # Default startup prefers wlr_vk_renderer when WLR_RENDERER is unset,
    # falls back cleanly on Vulkan failure or missing DRM device, and honors
    # WLR_RENDERER / WLR_RENDERER_FORCE_SOFTWARE / WLR_RENDER_NO_EXPLICIT_SYNC.
    drm_node=
    for n in /dev/dri/renderD*; do
        if [ -r "$n" ] && [ -w "$n" ]; then
            drm_node=$n
            break
        fi
    done

    if [ -z "$drm_node" ]; then
        echo "NOTE: no writable /dev/dri/renderD* node; verifying software fallback only"
        LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 \
            WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
        BIOME_PID=$!
        wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "default biome did not start without DRM"
        export WAYLAND_DISPLAY=$(sed -n 's/.*Running Biome on WAYLAND_DISPLAY=//p' "$RT/biome.log" | head -1)
        grep -q "Using wlroots Vulkan renderer" "$RT/biome.log" && fail "Vulkan unexpectedly selected without DRM"
        client win win a ssd
        wait_for "$RT/client-win.log" ready || fail "window not mapped in fallback mode"
        stop_biome
    else
        # 1. Default startup (WLR_RENDERER unset) selects Vulkan, enables explicit
        # sync, runs scanout fade-in/fade-out without modifier errors, and recovers
        # back onto Vulkan after a GPU reset.
        mkdir -p "$RT/cfg/Biome"
        printf '[LayerShell]\nfadingNamespaces=overlay-dim\n' > "$RT/cfg/Biome/Biome.conf"
        LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 \
            WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
        BIOME_PID=$!
        wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "vulkan biome did not start"
        export WAYLAND_DISPLAY=$(sed -n 's/.*Running Biome on WAYLAND_DISPLAY=//p' "$RT/biome.log" | head -1)
        grep -q "Using wlroots Vulkan renderer" "$RT/biome.log" || fail "Vulkan renderer not selected by default"
        grep -q "Explicit sync (linux-drm-syncobj-v1) enabled" "$RT/biome.log" ||
            fail "explicit sync not enabled on Vulkan"

        client win win a ssd
        wait_for "$RT/client-win.log" ready || fail "window not mapped on Vulkan"

        # Exercise explicit-sync timelines and color-representation on Vulkan.
        client sync explicit-sync "$drm_node" hold
        wait_for "$RT/client-sync.log" "^commit1 presented$" || fail "explicit-sync commit1 not presented on Vulkan"
        wait_for "$RT/client-sync.log" "^release1 signaled$" || fail "explicit-sync release1 not signaled on Vulkan"
        client color color-repr
        wait_for "$RT/client-color.log" "^color-repr committed$" || fail "color-repr failed on Vulkan"
        grep -q "^color-repr supported coeffs=6 " "$RT/client-color.log" || fail "BT.2020 not advertised on Vulkan"

        # Exercise ScanoutSnapshot fade-in and fade-out (capture_frozen_client_texture) under Vulkan.
        "$CLIENT" overlay-dim > "$RT/client-dim.log" 2>&1 &
        dim_pid=$!
        CLIENT_PIDS+=($dim_pid)
        wait_for "$RT/client-dim.log" ready || fail "overlay-dim not mapped on Vulkan"
        "$CLIENT" frame-pump 3 > "$RT/client-pump1.log" || fail "frame-pump during fade-in failed"
        kill "$dim_pid" 2>/dev/null; wait "$dim_pid" 2>/dev/null || true
        "$CLIENT" frame-pump 3 > "$RT/client-pump2.log" || fail "frame-pump during fade-out failed"
        grep -q "can't be used with modifier" "$RT/biome.log" && fail "Vulkan rejected buffer modifier during scanout fade"
        grep -q "skipping scanout fade" "$RT/biome.log" && fail "scanout fade failed under Vulkan"

        # Exercise per-toplevel ext-image-copy-capture (vulkan_read_pixels) on Vulkan.
        mkfifo "$RT/cap.in"
        exec 3<>"$RT/cap.in"
        "$CLIENT" capture < "$RT/cap.in" > "$RT/client-cap.log" 2>&1 &
        CLIENT_PIDS+=($!)
        wait_for "$RT/client-cap.log" "^toplevel-ready$" || fail "capture client did not see toplevel on Vulkan"
        printf 'start vk\n' >&3
        wait_for "$RT/client-cap.log" "^capture vk done$" || fail "per-toplevel capture failed on Vulkan"
        exec 3>&-

        # GPU reset with transient failure retries and recovers back onto Vulkan.
        touch "$RT/fail-next-vk-renderer" "$RT/fail-next-renderer" "$RT/renderer-lost"
        wait_for "$RT/biome.log" "Retrying renderer recreation" || fail "Vulkan reset retry not scheduled"
        wait_for "$RT/biome.log" "Renderer re-created after GPU reset" || fail "Vulkan renderer not recreated"
        [ "$(grep -c "Using wlroots Vulkan renderer" "$RT/biome.log")" -ge 2 ] ||
            fail "GPU reset recovery did not recreate Vulkan renderer"
        "$CLIENT" frame-pump 2 > "$RT/client-pump3.log" || fail "frame-pump after Vulkan recovery failed"
        stop_biome

        # 2. Vulkan creation failure falls back cleanly to GLES2 via wlr_renderer_autocreate().
        touch "$RT/fail-next-vk-renderer"
        LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 \
            WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
        BIOME_PID=$!
        wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "fallback biome did not start"
        export WAYLAND_DISPLAY=$(sed -n 's/.*Running Biome on WAYLAND_DISPLAY=//p' "$RT/biome.log" | head -1)
        grep -q "Vulkan renderer unavailable; falling back" "$RT/biome.log" || fail "missing Vulkan fallback log"
        grep -q "Using wlroots Vulkan renderer" "$RT/biome.log" && fail "Vulkan reported after fallback"
        "$CLIENT" frame-pump 2 > "$RT/client-fb.log" || fail "frame-pump failed on GLES2 fallback"
        stop_biome

        # 3. Explicit WLR_RENDERER=gles2 bypasses Vulkan preference.
        LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=gles2 \
            WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
        BIOME_PID=$!
        wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "gles2 override did not start"
        grep -q "Using wlroots Vulkan renderer" "$RT/biome.log" && fail "WLR_RENDERER=gles2 did not bypass Vulkan"
        grep -q "Vulkan renderer unavailable" "$RT/biome.log" && fail "WLR_RENDERER=gles2 still attempted Vulkan"
        stop_biome

        # 4. WLR_RENDERER_FORCE_SOFTWARE=1 bypasses Vulkan preference.
        LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER_FORCE_SOFTWARE=1 \
            WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
        BIOME_PID=$!
        wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "software override did not start"
        grep -q "Using wlroots Vulkan renderer" "$RT/biome.log" && fail "WLR_RENDERER_FORCE_SOFTWARE=1 did not bypass Vulkan"
        stop_biome

        # 5. WLR_RENDER_NO_EXPLICIT_SYNC=1 disables explicit sync under default Vulkan.
        LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDER_NO_EXPLICIT_SYNC=1 \
            WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
        BIOME_PID=$!
        wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "no-explicit-sync vulkan did not start"
        grep -q "Using wlroots Vulkan renderer" "$RT/biome.log" || fail "Vulkan not selected with WLR_RENDER_NO_EXPLICIT_SYNC"
        grep -q "Explicit sync (linux-drm-syncobj-v1) enabled" "$RT/biome.log" &&
            fail "WLR_RENDER_NO_EXPLICIT_SYNC=1 ignored under Vulkan"
        stop_biome
    fi
    ;;
vrr)
    # Fullscreen auto-VRR, unsupported-output caching, and wlr-output-management
    # adaptive-sync apply + Biome.conf persistence (including rejected startup fallback).
    export BIOME_SHIM_VRR_MODE="HEADLESS-1=ok,HEADLESS-2=reject"
    start_biome 2

    "$CLIENT" output-mgmt list > "$RT/client-om0.log" || fail "output-mgmt list 0 failed"
    grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=disabled" "$RT/client-om0.log" ||
        fail "HEADLESS-1 initial adaptive_sync not disabled"
    grep -qx "head HEADLESS-2 enabled=1 adaptive_sync=disabled" "$RT/client-om0.log" ||
        fail "HEADLESS-2 initial adaptive_sync not disabled"

    mkfifo "$RT/fs1.in"
    exec 3<>"$RT/fs1.in"
    "$CLIENT" fs-win fs1 < "$RT/fs1.in" > "$RT/client-fs1.log" 2>&1 &
    CLIENT_PIDS+=($!)
    wait_for "$RT/client-fs1.log" "^ready$" || fail "fs1 not ready"

    # Windowed frames must keep VRR disabled.
    printf 'pump 3\n' >&3
    wait_for "$RT/client-fs1.log" "^pumped 3$" || fail "fs1 windowed pump failed"
    grep -q "SHIM: vrr-commit HEADLESS-1 enabled" "$RT/biome.log" &&
        fail "VRR enabled while windowed"

    # Fullscreen on HEADLESS-1 auto-enables VRR without changing logical output-mgmt state.
    printf 'fs HEADLESS-1\npump 2\n' >&3
    wait_for "$RT/client-fs1.log" "^fs-done HEADLESS-1$" || fail "fs1 fullscreen failed"
    wait_for "$RT/client-fs1.log" "^pumped 2$" || fail "fs1 fullscreen pump failed"
    wait_for "$RT/biome.log" "SHIM: vrr-commit HEADLESS-1 enabled" ||
        fail "fullscreen did not auto-enable VRR on HEADLESS-1"
    [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 enabled' "$RT/biome.log")" -eq 1 ] ||
        fail "unexpected multiple VRR enables"
    "$CLIENT" output-mgmt list > "$RT/client-om-fs.log" || fail "output-mgmt list during fs failed"
    grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=disabled" "$RT/client-om-fs.log" ||
        fail "fullscreen auto-VRR leaked into logical wlr-output-management state"

    # Workspace switch away hides the fullscreen window -> VRR disables; switching back re-enables.
    "$CLIENT" workspaces 1 > "$RT/client-ws1.log" || fail "switch to ws 1 failed"
    wait_for "$RT/biome.log" "SHIM: vrr-commit HEADLESS-1 disabled" ||
        fail "VRR did not disable on workspace switch away"
    "$CLIENT" workspaces 0 > "$RT/client-ws0.log" || fail "switch to ws 0 failed"
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 enabled' "$RT/biome.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "VRR did not re-enable on workspace return"
        sleep 0.05
    done

    # Session lock occludes fullscreen -> VRR disables; unlock re-enables.
    client lock lock
    LOCK_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-lock.log" "^locked$" || fail "lock failed"
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")" -lt 2 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "VRR did not disable on session lock"
        sleep 0.05
    done
    kill -USR1 "$LOCK_PID"
    wait_for "$RT/client-lock.log" "^unlocked$" || fail "unlock failed"
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 enabled' "$RT/biome.log")" -lt 3 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "VRR did not re-enable on unlock"
        sleep 0.05
    done

    # Focusing a window on the other output (HEADLESS-2) leaves VRR enabled on HEADLESS-1.
    client winb win b
    WINB_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-winb.log" "^enter window$" || fail "winb did not take focus"
    [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")" -eq 2 ] ||
        fail "focusing window on HEADLESS-2 unexpectedly disabled VRR on HEADLESS-1"
    kill "$WINB_PID" 2>/dev/null
    wait "$WINB_PID" 2>/dev/null || true

    # Focusing another window on the same output (HEADLESS-1) demotes fullscreen -> VRR disables.
    "$CLIENT" vptr HEADLESS-1 > "$RT/client-vptr.log" || fail "vptr HEADLESS-1 failed"
    client winc win c
    WINC_PID=${CLIENT_PIDS[-1]}
    wait_for "$RT/client-winc.log" "^enter window$" || fail "winc did not take focus"
    deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
    while [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")" -lt 3 ]; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "VRR did not disable when fullscreen yielded focus"
        sleep 0.05
    done
    kill "$WINC_PID" 2>/dev/null
    wait "$WINC_PID" 2>/dev/null || true
    printf 'unfs\nquit\n' >&3
    exec 3>&-
    wait_for "$RT/client-fs1.log" "^fs-quit$" || fail "fs1 did not quit"

    # Fullscreen on HEADLESS-2 (rejects VRR) tests ONCE and caches as unsupported.
    mkfifo "$RT/fs2.in"
    exec 4<>"$RT/fs2.in"
    "$CLIENT" fs-win fs2 < "$RT/fs2.in" > "$RT/client-fs2.log" 2>&1 &
    CLIENT_PIDS+=($!)
    wait_for "$RT/client-fs2.log" "^ready$" || fail "fs2 not ready"
    printf 'fs HEADLESS-2\npump 5\nquit\n' >&4
    exec 4>&-
    wait_for "$RT/client-fs2.log" "^fs-quit$" || fail "fs2 did not finish"
    grep -q "output HEADLESS-2: adaptive sync rejected, caching as unsupported" "$RT/biome.log" ||
        fail "missing unsupported VRR cache log for HEADLESS-2"
    [ "$(grep -c 'SHIM: vrr-reject HEADLESS-2 test' "$RT/biome.log")" -eq 1 ] ||
        fail "rejected output HEADLESS-2 was re-tested instead of cached"

    # wlr-output-management-v1 apply: reject on HEADLESS-2, accept + persist on HEADLESS-1.
    "$CLIENT" output-mgmt set-vrr HEADLESS-2 on > "$RT/client-om-rej.log" || fail "set-vrr HEADLESS-2 failed to run"
    grep -qx "apply failed" "$RT/client-om-rej.log" || fail "set-vrr HEADLESS-2 on unexpectedly succeeded"

    "$CLIENT" output-mgmt set-vrr HEADLESS-1 on > "$RT/client-om-on.log" || fail "set-vrr HEADLESS-1 on failed to run"
    grep -qx "apply succeeded" "$RT/client-om-on.log" || fail "set-vrr HEADLESS-1 on did not succeed"
    "$CLIENT" output-mgmt list > "$RT/client-om1.log" || fail "output-mgmt list 1 failed"
    grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=enabled" "$RT/client-om1.log" ||
        fail "HEADLESS-1 did not report adaptive_sync=enabled after apply"
    grep -q 'HEADLESS-1\\adaptive_sync=true' "$RT/cfg/Biome/Biome.conf" ||
        fail "Biome.conf did not persist HEADLESS-1 adaptive_sync=true"

    # Explicit adaptive_sync=true stays enabled even with no fullscreen window.
    dis_before=$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")
    "$CLIENT" frame-pump 3 > "$RT/client-pump-vrr.log" || fail "frame-pump with explicit VRR failed"
    dis_after=$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")
    [ "$dis_before" -eq "$dis_after" ] || fail "explicit VRR was disabled on desktop frames"

    stop_biome

    # Restart Biome: persisted HEADLESS-1 adaptive_sync=true is restored at startup.
    start_biome 2
    grep -q "SHIM: vrr-commit HEADLESS-1 enabled" "$RT/biome.log" ||
        fail "persisted adaptive_sync=true not applied at startup"
    "$CLIENT" output-mgmt list > "$RT/client-om2.log" || fail "output-mgmt list 2 failed"
    grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=enabled" "$RT/client-om2.log" ||
        fail "HEADLESS-1 did not report adaptive_sync=enabled after restart"

    "$CLIENT" output-mgmt set-vrr HEADLESS-1 off > "$RT/client-om-off.log" || fail "set-vrr HEADLESS-1 off failed"
    grep -qx "apply succeeded" "$RT/client-om-off.log" || fail "set-vrr HEADLESS-1 off did not succeed"
    "$CLIENT" output-mgmt list > "$RT/client-om3.log" || fail "output-mgmt list 3 failed"
    grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=disabled" "$RT/client-om3.log" ||
        fail "HEADLESS-1 did not report adaptive_sync=disabled after off apply"
    grep -q 'HEADLESS-1\\adaptive_sync=false' "$RT/cfg/Biome/Biome.conf" ||
        fail "Biome.conf did not persist HEADLESS-1 adaptive_sync=false"
    stop_biome

    # Startup fallback: configured adaptive_sync=true on a rejecting output still comes up
    # enabled and caches the failure so fullscreen does not re-test.
    mkdir -p "$RT/cfg/Biome"
    printf '[Outputs]\nHEADLESS-2\\adaptive_sync=true\n' > "$RT/cfg/Biome/Biome.conf"
    start_biome 2
    grep -q "output HEADLESS-2: configured adaptive_sync rejected for mode, disabling" "$RT/biome.log" ||
        fail "startup fallback log missing for rejected HEADLESS-2"
    "$CLIENT" output-mgmt list > "$RT/client-om4.log" || fail "output-mgmt list 4 failed"
    grep -qx "head HEADLESS-2 enabled=1 adaptive_sync=disabled" "$RT/client-om4.log" ||
        fail "HEADLESS-2 did not come up enabled with adaptive_sync=disabled after startup fallback"
    mkfifo "$RT/fs3.in"
    exec 5<>"$RT/fs3.in"
    "$CLIENT" fs-win fs3 < "$RT/fs3.in" > "$RT/client-fs3.log" 2>&1 &
    CLIENT_PIDS+=($!)
    wait_for "$RT/client-fs3.log" "^ready$" || fail "fs3 not ready"
    printf 'fs HEADLESS-2\npump 3\nquit\n' >&5
    exec 5>&-
    wait_for "$RT/client-fs3.log" "^fs-quit$" || fail "fs3 did not finish"
    [ "$(grep -c 'SHIM: vrr-reject HEADLESS-2 test' "$RT/biome.log")" -eq 0 ] ||
        fail "startup-rejected HEADLESS-2 was re-tested on fullscreen"
    stop_biome
    ;;
auto-scale)
    # 1: Unconfigured outputs pick EDID-DPI default scales without writing Biome.conf:
    # - HEADLESS-1 (27" 4K external, 96 DPI target) -> 1.75
    # - eDP-1 (14" 2880x1800 internal, 105.6 DPI target) -> 2.25
    # - HDMI-A-1 (lying 4K TV 160x90 mm) -> 1.00
    # - DP-1 (27" 1440p desktop, 109 DPI < 1.20 deadzone) -> 1.00
    export BIOME_SHIM_OUTPUT_EDID="HEADLESS-1=3840x2160@597x336,HEADLESS-2=2880x1800@302x189:eDP-1,HEADLESS-3=3840x2160@160x90:HDMI-A-1,HEADLESS-4=2560x1440@597x336:DP-1"
    start_biome 4
    "$CLIENT" output-mgmt scales > "$RT/client-scales1.log" || fail "output-mgmt scales 1 failed"
    grep -qx "head HEADLESS-1 enabled=1 scale=1.75" "$RT/client-scales1.log" ||
        fail "27in 4K external did not auto-scale to 1.75"
    grep -qx "head eDP-1 enabled=1 scale=2.25" "$RT/client-scales1.log" ||
        fail "14in 2880x1800 internal did not auto-scale to 2.25"
    grep -qx "head HDMI-A-1 enabled=1 scale=1.00" "$RT/client-scales1.log" ||
        fail "lying 160x90mm TV did not stay at 1.00"
    grep -qx "head DP-1 enabled=1 scale=1.00" "$RT/client-scales1.log" ||
        fail "27in 1440p desktop did not stay at 1.00"
    [ ! -e "$RT/cfg/Biome/Biome.conf" ] || fail "startup auto-scale unexpectedly wrote Biome.conf"
    stop_biome

    # 2: Output entry with other keys (no scale key) still auto-scales; explicit
    # wlr-output-management-v1 apply persists scale=1 and overrides auto-scale on restart.
    export BIOME_SHIM_OUTPUT_EDID="HEADLESS-1=3840x2160@597x336"
    mkdir -p "$RT/cfg/Biome"
    printf '[Outputs]\nHEADLESS-1\\adaptive_sync=false\n' > "$RT/cfg/Biome/Biome.conf"
    start_biome 1
    "$CLIENT" output-mgmt scales > "$RT/client-scales2.log" || fail "output-mgmt scales 2 failed"
    grep -qx "head HEADLESS-1 enabled=1 scale=1.75" "$RT/client-scales2.log" ||
        fail "output with unrelated config key did not auto-scale to 1.75"

    "$CLIENT" output-mgmt set-scale HEADLESS-1 1.0 > "$RT/client-setscale.log" || fail "set-scale failed"
    grep -qx "apply succeeded" "$RT/client-setscale.log" || fail "set-scale did not succeed"
    grep -q 'HEADLESS-1\\scale=1$' "$RT/cfg/Biome/Biome.conf" ||
        fail "Biome.conf did not persist HEADLESS-1 scale=1"
    stop_biome

    start_biome 1
    "$CLIENT" output-mgmt scales > "$RT/client-scales3.log" || fail "output-mgmt scales 3 failed"
    grep -qx "head HEADLESS-1 enabled=1 scale=1.00" "$RT/client-scales3.log" ||
        fail "persisted scale=1 was overridden by auto-scale on restart"
    stop_biome
    ;;
tablet)
    # Native tablet-v2: hover, stroke past the edge, buttons, pad, lock mid-stroke, unplug.
    start_biome 1
    pen plug
    client t tablet-win t
    has t "^enter window"
    has t "^tablet test-tablet"
    pen "in 0.5 0.5" "tilt 10 -20"
    has t "^tool type 0x140"
    has t "^tool-in window"
    has t "^tool-tilt 10,-20"
    has t "^pad-enter window"
    pen "tip 1" "pressure 0.5"
    has t "^tool-down"
    has t "^tool-pressure 32767"
    pen "move 0.99 0.99" # off the window: the stroke keeps going
    has t "^tool-motion 827,503"
    hasnt t "^tool-out"
    pen "tip 0"
    has t "^tool-up"
    has t "^tool-out"
    pen "move 0.5 0.5" "button 331 1" "button 331 0" "pad-button 1 1" "pad-button 1 0" "pad-ring 90"
    has t "^tool-button 331 pressed"
    has t "^tool-button 331 released"
    has t "^pad-button 1 pressed"
    has t "^pad-ring 90"
    hasnt t "^pointer-button"

    # A client that doesn't bind it gets a pointer: tip = left, lower button = right.
    client w win w
    has w "^enter window"
    has t "^pad-leave"
    pen "move 0.5 0.501" "tip 1" "tip 0" "button 331 1" "button 331 0" out
    has w "^pointer-enter window"
    has w "^pointer-button 272 pressed"
    has w "^pointer-button 272 released"
    has w "^pointer-button 273 pressed"
    kill "${CLIENT_PIDS[1]}"
    wait_for "$RT/client-t.log" "^enter window" || fail "focus not returned"

    # Unplugged mid-press: the emulated button must not stay down.
    client w2 win w2
    has w2 "^enter window"
    pen "in 0.5 0.5" "tip 1" unplug
    has w2 "^pointer-button 272 pressed"
    has w2 "^pointer-button 272 released"
    has t "^tablet-removed"
    has t "^tool-removed"
    has t "^pad-removed"
    kill "${CLIENT_PIDS[2]}"
    kill "${CLIENT_PIDS[0]}"

    # A client-requested move follows the pen, so it ends up over the same spot.
    pen plug
    client m tablet-win m move
    has m "^enter window"
    pen "in 0.5 0.5"
    has m "^tool-motion"
    before=$(grep '^tool-motion' "$RT/client-m.log" | tail -1)
    pen "tip 1"
    has m "^moving"
    pen "move 0.6 0.6" "move 0.65 0.6"
    pen "tip 0"
    has m "^tool-up"
    after=$(grep '^tool-motion' "$RT/client-m.log" | tail -1)
    [ "$before" = "$after" ] || fail "window did not follow the pen ($before -> $after)"

    # Locking mid-stroke lifts the pen; the rest of the stroke goes nowhere.
    client s tablet-win s
    has s "^enter window"
    pen "move 0.5 0.5" "tip 1"
    has s "^tool-down"
    client lock lock
    has lock "^locked"
    has s "^tool-up"
    has s "^tool-out"
    has s "^pad-leave"
    lines=$(wc -l < "$RT/client-s.log")
    pen "move 0.51 0.5" "tip 0" "move 0.5 0.5" "tip 1" "tip 0"
    [ "$(wc -l < "$RT/client-s.log")" = "$lines" ] || fail "pen reached a window while locked"
    pen unplug
    stop_biome
    ;;
text-input)
    # text-input-v3 <-> input-method-v2: compose, commit, pass-through, popup, focus, lock.
    count() { grep -Ec "$2" "$RT/client-$1.log"; }
    start_biome 1
    client a text-win a
    has a "^ready"
    touch "$RT/key-48"
    has a "^key 48" # no IM: plain keys, no text-input focus
    hasnt a "^ti-enter"

    client im ime 100
    has a "^ti-enter window"
    has im "^im-surrounding hello 5 5"
    has im "^im-active"
    has im "^im-popup-rect 0,-20 2x20" # popup right below the cursor
    client im2 ime
    has im2 "^im-unavailable"
    kill "${CLIENT_PIDS[2]}"

    touch "$RT/key-30"
    has a "^ti-preedit x 0 1"
    touch "$RT/key-28"
    has a "^ti-commit 漢"
    has a "^ti-delete 1 0"
    hasnt a "^key (28|30)$"
    touch "$RT/key-48"
    has im "^im-key-up 48"
    sleep 0.2
    [ "$(count a '^key 48$')" = 2 ] || fail "passed-back key not delivered exactly once"
    [ "$(count a '^key-up 48$')" = 2 ] || fail "passed-back release not delivered exactly once"

    # Clicking the popup reaches the IM without moving keyboard focus.
    "$CLIENT" vptr - > "$RT/client-vptr.log" || fail "vptr failed"
    has im "^pointer-button 272 released"
    hasnt a "^(ti-)?leave"

    # A key held across a focus change ends up released in the new window.
    touch "$RT/down-48"
    for i in $(seq 100); do [ "$(count a '^key 48$')" = 3 ] && break; sleep 0.05; done
    client b win b
    has b "^enter window"
    has b "^enter-key 48"
    has a "^ti-leave window"
    has im "^im-inactive"
    touch "$RT/up-48"
    has b "^key-up 48"
    touch "$RT/key-30" # no text field here: the IM must not see it
    has b "^key 30"
    [ "$(count im '^im-key 30$')" = 1 ] || fail "IM got a key without an active text field"

    # Back again: re-activates although the client never disabled its text input.
    kill "${CLIENT_PIDS[3]}"
    for i in $(seq 100); do [ "$(count im '^im-active')" = 2 ] && break; sleep 0.05; done
    [ "$(count im '^im-active')" = 2 ] || fail "IM not re-activated"

    # The lock screen never goes through the IM.
    client lock lock
    has lock "^locked"
    for i in $(seq 100); do [ "$(count im '^im-inactive')" = 2 ] && break; sleep 0.05; done
    [ "$(count im '^im-inactive')" = 2 ] || fail "IM still active while locked"
    has lock "^enter HEADLESS"
    touch "$RT/key-30"
    has lock "^key 30"
    kill -USR1 "${CLIENT_PIDS[4]}"
    for i in $(seq 100); do [ "$(count im '^im-active')" = 3 ] && break; sleep 0.05; done
    [ "$(count im '^im-active')" = 3 ] || fail "IM not re-activated after unlock"

    # IM dies while active: typing keeps working.
    kill "${CLIENT_PIDS[1]}"
    for i in $(seq 100); do [ "$(count a '^ti-leave')" = 3 ] && break; sleep 0.05; done
    touch "$RT/key-30"
    has a "^key 30"

    # Near the bottom, a tall popup goes above the cursor.
    kill "${CLIENT_PIDS[0]}"
    client c text-win c 280
    has c "^ready"
    client im3 ime 300
    has im3 "^im-popup-rect 0,300 2x20"
    stop_biome
    ;;
*)
    echo "unknown scenario $SCENARIO"
    exit 2
    ;;
esac
echo "PASS: $SCENARIO"
