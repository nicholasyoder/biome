# SPDX-License-Identifier: LGPL-3.0-or-later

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
