# SPDX-License-Identifier: LGPL-3.0-or-later

# Lock focus with a window under it, then unplug the focused lock surface's output.
start_biome 2
client win win a
wait_for "$RT/client-win.log" "enter window" || fail "window not focused"
client lock lock
wait_for "$RT/client-lock.log" locked || fail "not locked"
wait_for "$RT/client-lock.log" "enter HEADLESS" || fail "lock surface not focused"
focused=$(sed -n 's/^enter //p' "$RT/client-lock.log" | tail -1)
touch "$RT/key-30"
wait_for "$RT/client-lock.log" "^key 30" || fail "key not delivered to lock surface"
touch "$RT/unplug-$focused"
wait_for "$RT/client-lock.log" "output-removed $focused" || fail "output not removed"
other=HEADLESS-1
[ "$focused" = HEADLESS-1 ] && other=HEADLESS-2
wait_for "$RT/client-lock.log" "enter $other" || fail "focus not moved to $other"
touch "$RT/key-30"
for i in $(seq 100); do [ "$(grep -c '^key 30' "$RT/client-lock.log")" -ge 2 ] && break; sleep 0.05; done
[ "$(grep -c '^key 30' "$RT/client-lock.log")" -ge 2 ] || fail "key lost after unplug"
grep -q "^key" "$RT/client-win.log" && fail "window received a key while locked"
stop_biome
