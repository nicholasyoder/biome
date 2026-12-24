# SPDX-License-Identifier: LGPL-3.0-or-later

# Unknown, empty, replayed, and wlroots-rejected activation tokens mark the
# target toplevel urgent without stealing focus, while valid fresh tokens
# still activate normally and clear urgency.
start_biome 1

mkfifo "$RT/wina.in" "$RT/winb.in"
exec 3<>"$RT/wina.in"
exec 4<>"$RT/winb.in"
"$CLIENT" activate-win a < "$RT/wina.in" > "$RT/client-wina.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-wina.log" "^ready$" || fail "wina not ready"
wait_for "$RT/client-wina.log" "^enter window$" || fail "wina not focused"

# Focused window with unknown token must not become urgent.
printf 'activate bogus-focused-token\n' >&3
wait_for "$RT/client-wina.log" "^activated bogus-focused-token$" || fail "wina focused activate failed"
"$CLIENT" workspaces - > "$RT/client-ws1.log" || fail "ws query 1 failed"
grep -qx "workspace id=0 name=1 active" "$RT/client-ws1.log" || fail "focused window became urgent"

# Map winb so wina loses focus.
"$CLIENT" activate-win b < "$RT/winb.in" > "$RT/client-winb.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-winb.log" "^ready$" || fail "winb not ready"
wait_for "$RT/client-winb.log" "^enter window$" || fail "winb not focused"
wait_for "$RT/client-wina.log" "^leave window$" || fail "wina did not lose focus"

# Unknown token on unfocused wina marks workspace 0 urgent without stealing focus.
printf 'activate bogus-unknown-token\n' >&3
wait_for "$RT/client-wina.log" "^activated bogus-unknown-token$" || fail "wina bogus activate failed"
"$CLIENT" workspaces - > "$RT/client-ws2.log" || fail "ws query 2 failed"
grep -qx "workspace id=0 name=1 active urgent" "$RT/client-ws2.log" || fail "unknown token did not mark urgent"
[ "$(grep -cx "enter window" "$RT/client-wina.log")" -eq 1 ] || fail "unknown token stole focus"

# Valid fresh token from focused winb still honors activation on wina and clears urgency.
touch "$RT/key-30"
wait_for "$RT/client-winb.log" "^key 30$" || fail "winb did not receive key"
printf 'token-fresh\n' >&4
wait_for "$RT/client-winb.log" "^token-fresh " || fail "winb did not mint fresh token"
fresh_tok=$(sed -n 's/^token-fresh //p' "$RT/client-winb.log" | tail -1)
printf 'activate %s\n' "$fresh_tok" >&3
wait_for "$RT/client-wina.log" "^activated $fresh_tok$" || fail "wina fresh activate failed"
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -cx "enter window" "$RT/client-wina.log")" -lt 2 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "fresh token did not focus wina"
    sleep 0.05
done
"$CLIENT" workspaces - > "$RT/client-ws3.log" || fail "ws query 3 failed"
grep -qx "workspace id=0 name=1 active" "$RT/client-ws3.log" || fail "focusing wina did not clear urgency"

# Replaying the already-consumed token on unfocused winb marks urgent without stealing focus.
printf 'activate %s\n' "$fresh_tok" >&4
wait_for "$RT/client-winb.log" "^activated $fresh_tok$" || fail "winb replay activate failed"
"$CLIENT" workspaces - > "$RT/client-ws4.log" || fail "ws query 4 failed"
grep -qx "workspace id=0 name=1 active urgent" "$RT/client-ws4.log" || fail "replayed token did not mark urgent"
[ "$(grep -cx "enter window" "$RT/client-winb.log")" -eq 1 ] || fail "replayed token stole focus"

# Honor a fresh token from wina to refocus winb and clear urgency.
touch "$RT/key-30"
wait_for "$RT/client-wina.log" "^key 30$" || fail "wina did not receive key"
printf 'token-fresh\n' >&3
wait_for "$RT/client-wina.log" "^token-fresh " || fail "wina did not mint fresh token"
fresh_tok2=$(sed -n 's/^token-fresh //p' "$RT/client-wina.log" | tail -1)
printf 'activate %s\n' "$fresh_tok2" >&4
wait_for "$RT/client-winb.log" "^activated $fresh_tok2$" || fail "winb fresh activate failed"
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -cx "enter window" "$RT/client-winb.log")" -lt 2 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "fresh token did not focus winb"
    sleep 0.05
done
"$CLIENT" workspaces - > "$RT/client-ws5.log" || fail "ws query 5 failed"
grep -qx "workspace id=0 name=1 active" "$RT/client-ws5.log" || fail "focusing winb did not clear urgency"

# wlroots-rejected token (invalid serial from unfocused wina) marks urgent without stealing focus.
printf 'token-bad\n' >&3
wait_for "$RT/client-wina.log" "^token-bad " || fail "wina did not get rejected token"
bad_tok=$(sed -n 's/^token-bad //p' "$RT/client-wina.log" | tail -1)
printf 'activate %s\n' "$bad_tok" >&3
wait_for "$RT/client-wina.log" "^activated $bad_tok$" || fail "wina bad activate failed"
"$CLIENT" workspaces - > "$RT/client-ws6.log" || fail "ws query 6 failed"
grep -qx "workspace id=0 name=1 active urgent" "$RT/client-ws6.log" || fail "wlroots-rejected token did not mark urgent"
[ "$(grep -cx "enter window" "$RT/client-wina.log")" -eq 2 ] || fail "wlroots-rejected token stole focus"

# Clear urgency once more and verify empty token string also marks urgent.
touch "$RT/key-30"
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -cx "key 30" "$RT/client-winb.log")" -lt 2 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "winb did not receive second key"
    sleep 0.05
done
printf 'token-fresh\n' >&4
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -c "^token-fresh " "$RT/client-winb.log")" -lt 2 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "winb did not mint second fresh token"
    sleep 0.05
done
fresh_tok3=$(sed -n 's/^token-fresh //p' "$RT/client-winb.log" | tail -1)
printf 'activate %s\n' "$fresh_tok3" >&3
wait_for "$RT/client-wina.log" "^activated $fresh_tok3$" || fail "wina third fresh activate failed"
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -cx "enter window" "$RT/client-wina.log")" -lt 3 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "third fresh token did not focus wina"
    sleep 0.05
done
"$CLIENT" workspaces - > "$RT/client-ws7.log" || fail "ws query 7 failed"
grep -qx "workspace id=0 name=1 active" "$RT/client-ws7.log" || fail "third focus did not clear urgency"

printf 'activate-empty\n' >&4
wait_for "$RT/client-winb.log" "^activated-empty$" || fail "winb empty activate failed"
"$CLIENT" workspaces - > "$RT/client-ws8.log" || fail "ws query 8 failed"
grep -qx "workspace id=0 name=1 active urgent" "$RT/client-ws8.log" || fail "empty token did not mark urgent"
[ "$(grep -cx "enter window" "$RT/client-winb.log")" -eq 2 ] || fail "empty token stole focus"

printf 'quit\n' >&3
printf 'quit\n' >&4
exec 3>&- 4>&-
stop_biome
