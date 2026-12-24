# SPDX-License-Identifier: LGPL-3.0-or-later

# Direct (unsupervised) runs must explicitly unset QT_WAYLAND_RECONNECT.
QT_WAYLAND_RECONNECT=1 WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=pixman \
    WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" -s "printf 'reconnect=%s\n' \"\$QT_WAYLAND_RECONNECT\" > '$RT/direct-env'; exit 0" \
    > "$RT/biome-direct.log" 2>&1 || fail "direct biome run failed"
grep -qx "reconnect=" "$RT/direct-env" || fail "direct biome did not unset QT_WAYLAND_RECONNECT"

# Supervised run: sibling -s launches once, survives compositor crashes,
# socket stays open on the same WAYLAND_DISPLAY, and crash marker coalesces.
mkfifo "$RT/session.ctl"
cat > "$RT/session.sh" <<EOF
#!/bin/sh
echo "started" >> "$RT/session.log"
printf 'pid=%s display=%s reconnect=%s\n' "\$\$" "\$WAYLAND_DISPLAY" "\$QT_WAYLAND_RECONNECT" > "$RT/session.info"
read code < "$RT/session.ctl"
exit "\${code:-0}"
EOF
chmod +x "$RT/session.sh"

start_biome 1 --supervise -s "$RT/session.sh"
wait_for "$RT/session.info" "^pid=" || fail "sibling -s command did not start"

[ "$(cat "/proc/$BIOME_PID/comm")" = "biome-supervise" ] || fail "supervisor comm was not biome-supervise"
grep -q "display=$WAYLAND_DISPLAY reconnect=1" "$RT/session.info" ||
    fail "session env missing WAYLAND_DISPLAY or QT_WAYLAND_RECONNECT=1"
SESS_PID=$(sed -n 's/^pid=\([0-9]*\).*/\1/p' "$RT/session.info")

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

CHILD1=$(find_child_biome) || fail "could not find biome compositor child"
[ "$CHILD1" != "$BIOME_PID" ] || fail "child pid matched supervisor"

client win1 win a
wait_for "$RT/client-win1.log" "^ready$" || fail "initial window did not map"

# Crash #1 (SIGSEGV): Biome restarts on same socket while -s stays alive.
kill -SEGV "$CHILD1"
deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt 2 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after SIGSEGV"
    sleep 0.05
done
CHILD2=$(find_child_biome) || fail "no biome child after restart 1"
[ "$CHILD2" != "$CHILD1" ] || fail "biome pid did not change after restart 1"
kill -0 "$SESS_PID" 2>/dev/null || fail "sibling -s died when biome crashed"
[ "$(grep -cx "started" "$RT/session.log")" -eq 1 ] || fail "sibling -s was relaunched on crash"

MARKER="$RT/biome-crash-incident"
[ -f "$MARKER" ] || fail "crash incident marker missing"
[ "$(stat -c %a "$MARKER")" = "600" ] || fail "crash incident marker mode was not 600"
grep -qx "signal=11" "$MARKER" || fail "marker missing signal=11"
grep -qx "exit_status=-1" "$MARKER" || fail "marker missing exit_status=-1"
grep -qx "count=1" "$MARKER" || fail "marker missing count=1"

client win2 win b
wait_for "$RT/client-win2.log" "^ready$" || fail "client could not connect after restart 1"

# Crash #2 (SIGABRT) before claiming marker: count coalesces to 2.
kill -ABRT "$CHILD2"
deadline=$(( $(date +%s%N) / 1000000 + 8000 ))
while [ "$(grep -c "Running Biome on WAYLAND_DISPLAY=$WAYLAND_DISPLAY" "$RT/biome.log")" -lt 3 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "biome did not restart after SIGABRT"
    sleep 0.05
done
grep -qx "signal=6" "$MARKER" || fail "coalesced marker missing signal=6"
grep -qx "count=2" "$MARKER" || fail "coalesced marker missing count=2"
mv "$MARKER" "$RT/biome-crash-incident.claimed" || fail "atomic rename claim failed"

# Normal logout (-s exits 9): supervisor terminates Biome cleanly and exits 9.
printf '9\n' > "$RT/session.ctl"
for i in $(seq 100); do kill -0 "$BIOME_PID" 2>/dev/null || break; sleep 0.1; done
wait "$BIOME_PID"
status=$?
BIOME_PID=
[ "$status" = 9 ] || fail "supervisor exited with $status, expected 9"
[ ! -e "$RT/$WAYLAND_DISPLAY" ] || fail "Wayland socket was not unlinked on exit"
[ ! -e "$RT/$WAYLAND_DISPLAY.lock" ] || fail "Wayland lockfile was not unlinked on exit"
