# SPDX-License-Identifier: LGPL-3.0-or-later

# 1. Non-restartable fatal exit (bad backend / bad lock-state fd) ends immediately.
WLR_BACKENDS=nonexistent \
    WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" --supervise > "$RT/fatal.log" 2>&1
fatal_status=$?
[ "$fatal_status" = 78 ] || fail "expected fatal exit 78 for bad backend, got $fatal_status"
grep -q "non-restartable fatal status 78" "$RT/fatal.log" || fail "supervisor did not log non-restartable fatal exit"

"$BIOME" --socket-fd=99 --display-name=wayland-0 --lock-state-fd=98 > "$RT/badfd.log" 2>&1
badfd_status=$?
[ "$badfd_status" = 78 ] || fail "expected fatal exit 78 for bad lock-state fd, got $badfd_status"

# 2. 3 crashes in 60 s triggers crash-loop cap and reaps orphans (SIGTERM + SIGKILL).
cat > "$RT/orphan_session.sh" <<EOF
#!/bin/sh
sleep 300 &
P1=\$!
sh -c 'trap "" TERM; sleep 300' &
P2=\$!
printf '%s %s\n' "\$P1" "\$P2" > "$RT/orphans.pids"
exec sleep 300
EOF
chmod +x "$RT/orphan_session.sh"

start_biome 1 --supervise -s "$RT/orphan_session.sh"
wait_for "$RT/orphans.pids" "^[0-9]+ [0-9]+$" || fail "orphan grandchildren did not start"
read -r ORPHAN1 ORPHAN2 < "$RT/orphans.pids"
kill -0 "$ORPHAN1" 2>/dev/null || fail "orphan1 not running"
kill -0 "$ORPHAN2" 2>/dev/null || fail "orphan2 not running"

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

for n in 1 2 3; do
    CHILD=$(find_child_biome) || fail "could not find biome child for crash $n"
    kill -9 "$CHILD"
    if [ "$n" -lt 3 ]; then
        deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
        while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt $((n + 1)) ]; do
            [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after crash $n"
            sleep 0.05
        done
    fi
done

for i in $(seq 120); do kill -0 "$BIOME_PID" 2>/dev/null || break; sleep 0.1; done
wait "$BIOME_PID"
loop_status=$?
BIOME_PID=
[ "$loop_status" = 1 ] || fail "expected exit 1 on crash-loop cap, got $loop_status"
grep -q "Crash-loop limit reached" "$RT/biome.log" || fail "crash-loop limit message missing"
kill -0 "$ORPHAN1" 2>/dev/null && fail "normal orphan $ORPHAN1 survived session end"
kill -0 "$ORPHAN2" 2>/dev/null && fail "stubborn SIGTERM-ignoring orphan $ORPHAN2 survived session end"
[ ! -e "$RT/$WAYLAND_DISPLAY" ] || fail "socket left behind after crash-loop exit"
[ ! -e "$RT/$WAYLAND_DISPLAY.lock" ] || fail "lockfile left behind after crash-loop exit"
