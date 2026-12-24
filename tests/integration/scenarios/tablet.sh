# SPDX-License-Identifier: LGPL-3.0-or-later

# Native tablet-v2: hover, stroke past the edge, buttons, pad, lock mid-stroke, unplug.
start_biome 1
pen plug
client t tablet-win t
has t "^enter window"
has t "^tablet test-tablet"
pen "in 0.5 0.5" "tilt 10 -20"
has t "^tool type 0x140"
has t "^tool-in window"
has t "^tool-tilt 10,-20"
has t "^pad-enter window"
pen "tip 1" "pressure 0.5"
has t "^tool-down"
has t "^tool-pressure 32767"
pen "move 0.99 0.99" # off the window: the stroke keeps going
has t "^tool-motion 827,503"
hasnt t "^tool-out"
pen "tip 0"
has t "^tool-up"
has t "^tool-out"
pen "move 0.5 0.5" "button 331 1" "button 331 0" "pad-button 1 1" "pad-button 1 0" "pad-ring 90"
has t "^tool-button 331 pressed"
has t "^tool-button 331 released"
has t "^pad-button 1 pressed"
has t "^pad-ring 90"
hasnt t "^pointer-button"

# A client that doesn't bind it gets a pointer: tip = left, lower button = right.
client w win w
has w "^enter window"
has t "^pad-leave"
pen "move 0.5 0.501" "tip 1" "tip 0" "button 331 1" "button 331 0" out
has w "^pointer-enter window"
has w "^pointer-button 272 pressed"
has w "^pointer-button 272 released"
has w "^pointer-button 273 pressed"
kill "${CLIENT_PIDS[1]}"
wait_for "$RT/client-t.log" "^enter window" || fail "focus not returned"

# Unplugged mid-press: the emulated button must not stay down.
client w2 win w2
has w2 "^enter window"
pen "in 0.5 0.5" "tip 1" unplug
has w2 "^pointer-button 272 pressed"
has w2 "^pointer-button 272 released"
has t "^tablet-removed"
has t "^tool-removed"
has t "^pad-removed"
kill "${CLIENT_PIDS[2]}"
kill "${CLIENT_PIDS[0]}"

# A client-requested move follows the pen, so it ends up over the same spot.
pen plug
client m tablet-win m move
has m "^enter window"
pen "in 0.5 0.5"
has m "^tool-motion"
before=$(grep '^tool-motion' "$RT/client-m.log" | tail -1)
pen "tip 1"
has m "^moving"
pen "move 0.6 0.6" "move 0.65 0.6"
pen "tip 0"
has m "^tool-up"
after=$(grep '^tool-motion' "$RT/client-m.log" | tail -1)
[ "$before" = "$after" ] || fail "window did not follow the pen ($before -> $after)"

# Locking mid-stroke lifts the pen; the rest of the stroke goes nowhere.
client s tablet-win s
has s "^enter window"
pen "move 0.5 0.5" "tip 1"
has s "^tool-down"
client lock lock
has lock "^locked"
has s "^tool-up"
has s "^tool-out"
has s "^pad-leave"
lines=$(wc -l < "$RT/client-s.log")
pen "move 0.51 0.5" "tip 0" "move 0.5 0.5" "tip 1" "tip 0"
[ "$(wc -l < "$RT/client-s.log")" = "$lines" ] || fail "pen reached a window while locked"
pen unplug
stop_biome
