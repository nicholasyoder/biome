# SPDX-License-Identifier: LGPL-3.0-or-later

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
