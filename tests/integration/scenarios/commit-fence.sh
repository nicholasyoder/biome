# SPDX-License-Identifier: LGPL-3.0-or-later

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
