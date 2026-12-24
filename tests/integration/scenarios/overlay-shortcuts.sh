# SPDX-License-Identifier: LGPL-3.0-or-later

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
