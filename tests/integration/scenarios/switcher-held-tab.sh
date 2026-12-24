# SPDX-License-Identifier: LGPL-3.0-or-later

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
