# SPDX-License-Identifier: LGPL-3.0-or-later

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
