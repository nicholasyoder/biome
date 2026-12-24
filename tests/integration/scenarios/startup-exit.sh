# SPDX-License-Identifier: LGPL-3.0-or-later

# Exits with the -s command, through teardown with live clients of each kind.
printf '%s win a > %s/client-win.log &\n%s panel > %s/client-panel.log &\n%s lock > %s/client-lock.log &\nsleep 1\nexit 7\n' \
    "$CLIENT" "$RT" "$CLIENT" "$RT" "$CLIENT" "$RT" > "$RT/startup.sh"
start_biome 1 -s "sh $RT/startup.sh"
for i in $(seq 150); do kill -0 "$BIOME_PID" 2>/dev/null || break; sleep 0.1; done
wait "$BIOME_PID"
status=$?
BIOME_PID=
[ "$status" = 7 ] || fail "biome exited with $status, expected 7"
grep -q locked "$RT/client-lock.log" || fail "lock never confirmed"
