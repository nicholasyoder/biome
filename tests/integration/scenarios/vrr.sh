# SPDX-License-Identifier: LGPL-3.0-or-later

# Fullscreen auto-VRR, unsupported-output caching, and wlr-output-management
# adaptive-sync apply + Biome.conf persistence (including rejected startup fallback).
export BIOME_SHIM_VRR_MODE="HEADLESS-1=ok,HEADLESS-2=reject"
start_biome 2

"$CLIENT" output-mgmt list > "$RT/client-om0.log" || fail "output-mgmt list 0 failed"
grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=disabled" "$RT/client-om0.log" ||
    fail "HEADLESS-1 initial adaptive_sync not disabled"
grep -qx "head HEADLESS-2 enabled=1 adaptive_sync=disabled" "$RT/client-om0.log" ||
    fail "HEADLESS-2 initial adaptive_sync not disabled"

mkfifo "$RT/fs1.in"
exec 3<>"$RT/fs1.in"
"$CLIENT" fs-win fs1 < "$RT/fs1.in" > "$RT/client-fs1.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-fs1.log" "^ready$" || fail "fs1 not ready"

# Windowed frames must keep VRR disabled.
printf 'pump 3\n' >&3
wait_for "$RT/client-fs1.log" "^pumped 3$" || fail "fs1 windowed pump failed"
grep -q "SHIM: vrr-commit HEADLESS-1 enabled" "$RT/biome.log" &&
    fail "VRR enabled while windowed"

# Fullscreen on HEADLESS-1 auto-enables VRR without changing logical output-mgmt state.
printf 'fs HEADLESS-1\npump 2\n' >&3
wait_for "$RT/client-fs1.log" "^fs-done HEADLESS-1$" || fail "fs1 fullscreen failed"
wait_for "$RT/client-fs1.log" "^pumped 2$" || fail "fs1 fullscreen pump failed"
wait_for "$RT/biome.log" "SHIM: vrr-commit HEADLESS-1 enabled" ||
    fail "fullscreen did not auto-enable VRR on HEADLESS-1"
[ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 enabled' "$RT/biome.log")" -eq 1 ] ||
    fail "unexpected multiple VRR enables"
"$CLIENT" output-mgmt list > "$RT/client-om-fs.log" || fail "output-mgmt list during fs failed"
grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=disabled" "$RT/client-om-fs.log" ||
    fail "fullscreen auto-VRR leaked into logical wlr-output-management state"

# Workspace switch away hides the fullscreen window -> VRR disables; switching back re-enables.
"$CLIENT" workspaces 1 > "$RT/client-ws1.log" || fail "switch to ws 1 failed"
wait_for "$RT/biome.log" "SHIM: vrr-commit HEADLESS-1 disabled" ||
    fail "VRR did not disable on workspace switch away"
"$CLIENT" workspaces 0 > "$RT/client-ws0.log" || fail "switch to ws 0 failed"
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 enabled' "$RT/biome.log")" -lt 2 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "VRR did not re-enable on workspace return"
    sleep 0.05
done

# Session lock occludes fullscreen -> VRR disables; unlock re-enables.
client lock lock
LOCK_PID=${CLIENT_PIDS[-1]}
wait_for "$RT/client-lock.log" "^locked$" || fail "lock failed"
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")" -lt 2 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "VRR did not disable on session lock"
    sleep 0.05
done
kill -USR1 "$LOCK_PID"
wait_for "$RT/client-lock.log" "^unlocked$" || fail "unlock failed"
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 enabled' "$RT/biome.log")" -lt 3 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "VRR did not re-enable on unlock"
    sleep 0.05
done

# Focusing a window on the other output (HEADLESS-2) leaves VRR enabled on HEADLESS-1.
client winb win b
WINB_PID=${CLIENT_PIDS[-1]}
wait_for "$RT/client-winb.log" "^enter window$" || fail "winb did not take focus"
[ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")" -eq 2 ] ||
    fail "focusing window on HEADLESS-2 unexpectedly disabled VRR on HEADLESS-1"
kill "$WINB_PID" 2>/dev/null
wait "$WINB_PID" 2>/dev/null || true

# Focusing another window on the same output (HEADLESS-1) demotes fullscreen -> VRR disables.
"$CLIENT" vptr HEADLESS-1 > "$RT/client-vptr.log" || fail "vptr HEADLESS-1 failed"
client winc win c
WINC_PID=${CLIENT_PIDS[-1]}
wait_for "$RT/client-winc.log" "^enter window$" || fail "winc did not take focus"
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")" -lt 3 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "VRR did not disable when fullscreen yielded focus"
    sleep 0.05
done
kill "$WINC_PID" 2>/dev/null
wait "$WINC_PID" 2>/dev/null || true
printf 'unfs\nquit\n' >&3
exec 3>&-
wait_for "$RT/client-fs1.log" "^fs-quit$" || fail "fs1 did not quit"

# Fullscreen on HEADLESS-2 (rejects VRR) tests ONCE and caches as unsupported.
mkfifo "$RT/fs2.in"
exec 4<>"$RT/fs2.in"
"$CLIENT" fs-win fs2 < "$RT/fs2.in" > "$RT/client-fs2.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-fs2.log" "^ready$" || fail "fs2 not ready"
printf 'fs HEADLESS-2\npump 5\nquit\n' >&4
exec 4>&-
wait_for "$RT/client-fs2.log" "^fs-quit$" || fail "fs2 did not finish"
grep -q "output HEADLESS-2: adaptive sync rejected, caching as unsupported" "$RT/biome.log" ||
    fail "missing unsupported VRR cache log for HEADLESS-2"
[ "$(grep -c 'SHIM: vrr-reject HEADLESS-2 test' "$RT/biome.log")" -eq 1 ] ||
    fail "rejected output HEADLESS-2 was re-tested instead of cached"

# wlr-output-management-v1 apply: reject on HEADLESS-2, accept + persist on HEADLESS-1.
"$CLIENT" output-mgmt set-vrr HEADLESS-2 on > "$RT/client-om-rej.log" || fail "set-vrr HEADLESS-2 failed to run"
grep -qx "apply failed" "$RT/client-om-rej.log" || fail "set-vrr HEADLESS-2 on unexpectedly succeeded"

"$CLIENT" output-mgmt set-vrr HEADLESS-1 on > "$RT/client-om-on.log" || fail "set-vrr HEADLESS-1 on failed to run"
grep -qx "apply succeeded" "$RT/client-om-on.log" || fail "set-vrr HEADLESS-1 on did not succeed"
"$CLIENT" output-mgmt list > "$RT/client-om1.log" || fail "output-mgmt list 1 failed"
grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=enabled" "$RT/client-om1.log" ||
    fail "HEADLESS-1 did not report adaptive_sync=enabled after apply"
grep -q 'HEADLESS-1\\adaptive_sync=true' "$RT/cfg/Biome/Biome.conf" ||
    fail "Biome.conf did not persist HEADLESS-1 adaptive_sync=true"

# Explicit adaptive_sync=true stays enabled even with no fullscreen window.
dis_before=$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")
"$CLIENT" frame-pump 3 > "$RT/client-pump-vrr.log" || fail "frame-pump with explicit VRR failed"
dis_after=$(grep -c 'SHIM: vrr-commit HEADLESS-1 disabled' "$RT/biome.log")
[ "$dis_before" -eq "$dis_after" ] || fail "explicit VRR was disabled on desktop frames"

stop_biome

# Restart Biome: persisted HEADLESS-1 adaptive_sync=true is restored at startup.
start_biome 2
grep -q "SHIM: vrr-commit HEADLESS-1 enabled" "$RT/biome.log" ||
    fail "persisted adaptive_sync=true not applied at startup"
"$CLIENT" output-mgmt list > "$RT/client-om2.log" || fail "output-mgmt list 2 failed"
grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=enabled" "$RT/client-om2.log" ||
    fail "HEADLESS-1 did not report adaptive_sync=enabled after restart"

"$CLIENT" output-mgmt set-vrr HEADLESS-1 off > "$RT/client-om-off.log" || fail "set-vrr HEADLESS-1 off failed"
grep -qx "apply succeeded" "$RT/client-om-off.log" || fail "set-vrr HEADLESS-1 off did not succeed"
"$CLIENT" output-mgmt list > "$RT/client-om3.log" || fail "output-mgmt list 3 failed"
grep -qx "head HEADLESS-1 enabled=1 adaptive_sync=disabled" "$RT/client-om3.log" ||
    fail "HEADLESS-1 did not report adaptive_sync=disabled after off apply"
grep -q 'HEADLESS-1\\adaptive_sync=false' "$RT/cfg/Biome/Biome.conf" ||
    fail "Biome.conf did not persist HEADLESS-1 adaptive_sync=false"
stop_biome

# Startup fallback: configured adaptive_sync=true on a rejecting output still comes up
# enabled and caches the failure so fullscreen does not re-test.
mkdir -p "$RT/cfg/Biome"
printf '[Outputs]\nHEADLESS-2\\adaptive_sync=true\n' > "$RT/cfg/Biome/Biome.conf"
start_biome 2
grep -q "output HEADLESS-2: configured adaptive_sync rejected for mode, disabling" "$RT/biome.log" ||
    fail "startup fallback log missing for rejected HEADLESS-2"
"$CLIENT" output-mgmt list > "$RT/client-om4.log" || fail "output-mgmt list 4 failed"
grep -qx "head HEADLESS-2 enabled=1 adaptive_sync=disabled" "$RT/client-om4.log" ||
    fail "HEADLESS-2 did not come up enabled with adaptive_sync=disabled after startup fallback"
mkfifo "$RT/fs3.in"
exec 5<>"$RT/fs3.in"
"$CLIENT" fs-win fs3 < "$RT/fs3.in" > "$RT/client-fs3.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-fs3.log" "^ready$" || fail "fs3 not ready"
printf 'fs HEADLESS-2\npump 3\nquit\n' >&5
exec 5>&-
wait_for "$RT/client-fs3.log" "^fs-quit$" || fail "fs3 did not finish"
[ "$(grep -c 'SHIM: vrr-reject HEADLESS-2 test' "$RT/biome.log")" -eq 0 ] ||
    fail "startup-rejected HEADLESS-2 was re-tested on fullscreen"
stop_biome
