# SPDX-License-Identifier: LGPL-3.0-or-later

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
