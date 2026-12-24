# SPDX-License-Identifier: LGPL-3.0-or-later

# While locked: drag starts are rejected even with a live pointer press serial,
# active per-toplevel capture sessions are revoked, new capture requests are
# inert, pre-lock handles stay inert after unlock, and fresh captures resume.
start_biome 1
client win win a
wait_for "$RT/client-win.log" "^ready$" || fail "window not mapped"

mkfifo "$RT/cap.in"
exec 3<>"$RT/cap.in"
"$CLIENT" capture < "$RT/cap.in" > "$RT/client-cap.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-cap.log" "^toplevel-ready$" || fail "capture client did not see toplevel"

printf 'start pre\n' >&3
wait_for "$RT/client-cap.log" "^capture pre done$" || fail "pre-lock capture session did not start"

client lock lock drag-on-click
LOCK_PID=${CLIENT_PIDS[-1]}
wait_for "$RT/client-lock.log" "^locked$" || fail "not locked"
wait_for "$RT/client-cap.log" "^capture pre stopped$" || fail "active capture was not revoked on lock"

# New capture request while locked yields an inert source (immediately stopped).
printf 'start during\n' >&3
wait_for "$RT/client-cap.log" "^capture during stopped$" || fail "capture while locked was not rejected"
grep -qx "capture during done" "$RT/client-cap.log" && fail "capture while locked unexpectedly succeeded"

# Pointer press on lock surface gives a live grab serial; start_drag must still be cancelled.
client vptr vptr HEADLESS-1 press-hold
VPTR_PID=${CLIENT_PIDS[-1]}
wait_for "$RT/client-lock.log" "^drag-requested$" || fail "lock surface did not request drag"
wait_for "$RT/client-lock.log" "^drag-cancelled$" || fail "drag while locked was not rejected"
kill "$VPTR_PID" 2>/dev/null

# Unlock: pre-lock capture source handle remains inert; fresh source works again.
kill -USR1 "$LOCK_PID"
wait_for "$RT/client-lock.log" "^unlocked$" || fail "lock did not unlock"
printf 'reuse pre after-old\n' >&3
wait_for "$RT/client-cap.log" "^capture after-old stopped$" || fail "pre-lock source handle stayed live across lock"
grep -qx "capture after-old done" "$RT/client-cap.log" && fail "pre-lock source handle unexpectedly worked after unlock"

printf 'start after-new\n' >&3
wait_for "$RT/client-cap.log" "^capture after-new done$" || fail "fresh capture after unlock failed"
printf 'quit\n' >&3
exec 3>&-
stop_biome
