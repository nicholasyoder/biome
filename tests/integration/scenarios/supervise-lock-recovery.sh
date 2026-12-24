# SPDX-License-Identifier: LGPL-3.0-or-later

# Crashing while locked must restart pre-locked (black cover, no focus/capture
# leaks) until a lock client takes over and unlocks; crashing after unlock
# must restart unlocked.
start_biome 1 --supervise

find_child_biome() {
    local p
    for p in /proc/[0-9]*; do
        local pid=${p#/proc/}
        [ -r "$p/comm" ] && [ -r "$p/stat" ] || continue
        [ "$(cat "$p/comm" 2>/dev/null)" = "biome" ] || continue
        local ppid=$(awk -F')' '{print $NF}' "$p/stat" 2>/dev/null | awk '{print $2}')
        if [ "$ppid" = "$BIOME_PID" ]; then
            echo "$pid"
            return 0
        fi
    done
    return 1
}

client win1 win a
wait_for "$RT/client-win1.log" "^enter window$" || fail "win1 not focused"
client lock1 lock
wait_for "$RT/client-lock1.log" "^locked$" || fail "lock1 not locked"

CHILD1=$(find_child_biome) || fail "could not find biome child 1"
kill -9 "$CHILD1"
deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt 2 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after SIGKILL while locked"
    sleep 0.05
done
grep -q "Session lock pre-engaged from supervisor lock-state" "$RT/biome.log" ||
    fail "restarted biome did not pre-engage session lock"

# Normal window + capture connected while pre-locked must get neither focus nor capture.
client win2 win b
wait_for "$RT/client-win2.log" "^ready$" || fail "win2 did not map"
mkfifo "$RT/cap.in"
exec 3<>"$RT/cap.in"
"$CLIENT" capture < "$RT/cap.in" > "$RT/client-cap.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-cap.log" "^toplevel-ready$" || fail "capture did not see win2"
printf 'start prelocked\n' >&3
wait_for "$RT/client-cap.log" "^capture prelocked stopped$" || fail "capture was not blocked while pre-locked"
touch "$RT/key-30"
sleep 0.2
grep -q "^enter window$" "$RT/client-win2.log" && fail "win2 got keyboard focus while pre-locked"
grep -q "^key 30$" "$RT/client-win2.log" && fail "win2 received key while pre-locked"

# Replacement locker claims the pre-engaged lock and unlocks normally.
client lock2 lock
LOCK2_PID=${CLIENT_PIDS[-1]}
wait_for "$RT/client-lock2.log" "^locked$" || fail "replacement locker could not claim pre-engaged lock"
kill -USR1 "$LOCK2_PID"
wait_for "$RT/client-lock2.log" "^unlocked$" || fail "replacement locker did not unlock"
wait_for "$RT/client-win2.log" "^enter window$" || fail "win2 did not gain focus after unlock"
printf 'quit\n' >&3
exec 3>&-

# Crashing AFTER unlock must restart unlocked (memfd cleared to 0).
CHILD2=$(find_child_biome) || fail "could not find biome child 2"
kill -SEGV "$CHILD2"
deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt 3 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after unlocked crash"
    sleep 0.05
done
[ "$(grep -c "Session lock pre-engaged from supervisor lock-state" "$RT/biome.log")" -eq 1 ] ||
    fail "biome pre-engaged lock after an unlocked crash"
client win3 win c
wait_for "$RT/client-win3.log" "^enter window$" || fail "win3 did not get focus after unlocked restart"

stop_biome
