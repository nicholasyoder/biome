# SPDX-License-Identifier: LGPL-3.0-or-later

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
