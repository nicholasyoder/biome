# SPDX-License-Identifier: LGPL-3.0-or-later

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
