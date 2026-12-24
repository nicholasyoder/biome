# SPDX-License-Identifier: LGPL-3.0-or-later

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
