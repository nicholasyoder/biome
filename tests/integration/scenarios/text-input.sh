# SPDX-License-Identifier: LGPL-3.0-or-later

# text-input-v3 <-> input-method-v2: compose, commit, pass-through, popup, focus, lock.
count() { grep -Ec "$2" "$RT/client-$1.log"; }
start_biome 1
client a text-win a
has a "^ready"
touch "$RT/key-48"
has a "^key 48" # no IM: plain keys, no text-input focus
hasnt a "^ti-enter"

client im ime 100
has a "^ti-enter window"
has im "^im-surrounding hello 5 5"
has im "^im-active"
has im "^im-popup-rect 0,-20 2x20" # popup right below the cursor
client im2 ime
has im2 "^im-unavailable"
kill "${CLIENT_PIDS[2]}"

touch "$RT/key-30"
has a "^ti-preedit x 0 1"
touch "$RT/key-28"
has a "^ti-commit 漢"
has a "^ti-delete 1 0"
hasnt a "^key (28|30)$"
touch "$RT/key-48"
has im "^im-key-up 48"
sleep 0.2
[ "$(count a '^key 48$')" = 2 ] || fail "passed-back key not delivered exactly once"
[ "$(count a '^key-up 48$')" = 2 ] || fail "passed-back release not delivered exactly once"

# Clicking the popup reaches the IM without moving keyboard focus.
"$CLIENT" vptr - > "$RT/client-vptr.log" || fail "vptr failed"
has im "^pointer-button 272 released"
hasnt a "^(ti-)?leave"

# A key held across a focus change ends up released in the new window.
touch "$RT/down-48"
for i in $(seq 100); do [ "$(count a '^key 48$')" = 3 ] && break; sleep 0.05; done
client b win b
has b "^enter window"
has b "^enter-key 48"
has a "^ti-leave window"
has im "^im-inactive"
touch "$RT/up-48"
has b "^key-up 48"
touch "$RT/key-30" # no text field here: the IM must not see it
has b "^key 30"
[ "$(count im '^im-key 30$')" = 1 ] || fail "IM got a key without an active text field"

# Back again: re-activates although the client never disabled its text input.
kill "${CLIENT_PIDS[3]}"
for i in $(seq 100); do [ "$(count im '^im-active')" = 2 ] && break; sleep 0.05; done
[ "$(count im '^im-active')" = 2 ] || fail "IM not re-activated"

# The lock screen never goes through the IM.
client lock lock
has lock "^locked"
for i in $(seq 100); do [ "$(count im '^im-inactive')" = 2 ] && break; sleep 0.05; done
[ "$(count im '^im-inactive')" = 2 ] || fail "IM still active while locked"
has lock "^enter HEADLESS"
touch "$RT/key-30"
has lock "^key 30"
kill -USR1 "${CLIENT_PIDS[4]}"
for i in $(seq 100); do [ "$(count im '^im-active')" = 3 ] && break; sleep 0.05; done
[ "$(count im '^im-active')" = 3 ] || fail "IM not re-activated after unlock"

# IM dies while active: typing keeps working.
kill "${CLIENT_PIDS[1]}"
for i in $(seq 100); do [ "$(count a '^ti-leave')" = 3 ] && break; sleep 0.05; done
touch "$RT/key-30"
has a "^key 30"

# Near the bottom, a tall popup goes above the cursor.
kill "${CLIENT_PIDS[0]}"
client c text-win c 280
has c "^ready"
client im3 ime 300
has im3 "^im-popup-rect 0,300 2x20"
stop_biome
