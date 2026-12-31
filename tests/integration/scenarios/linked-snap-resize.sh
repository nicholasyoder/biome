# SPDX-License-Identifier: LGPL-3.0-or-later

# Linked resizing: dragging a shared edge of snapped windows resizes the neighbors,
# new windows fill the remaining space, and a screen-edge drag detaches.
chord() { "$CLIENT" vchord "$1" > "$RT/client-vchord.log" || fail "vchord $1 failed"; }
last_size() { sed -n 's/^toplevel-size //p' "$1" | tail -1; }
wait_size() {
    local log=$1 pattern=$2 desc=$3 i
    for i in $(seq 60); do [[ "$(last_size "$log")" =~ ^$pattern$ ]] && return; sleep 0.05; done
    fail "$desc: size is $(last_size "$log"), expected $pattern"
}
resize() { "$CLIENT" resize-drag "$@" 50 || fail "resize-drag $* failed"; }

start_biome 1

client a win a resizable
WIN_A=$RT/client-a.log
wait_for "$WIN_A" "^enter window$" || fail "window a not focused"
chord logo-left
wait_size "$WIN_A" '640x720' "A snap left half"

# Bottom-right quadrant: the bottom is the screen edge, so only the right edge moves.
resize 600 600 760 500
wait_size "$WIN_A" '800x720' "A widened alone, still snapped"

client b win b resizable
WIN_B=$RT/client-b.log
wait_for "$WIN_B" "^enter window$" || fail "window b not focused"
chord logo-right
wait_size "$WIN_B" '480x720' "B fills the remaining width"

# From B's side; A follows.
resize 850 600 550 600
wait_size "$WIN_B" '780x720' "B grew left"
wait_size "$WIN_A" '500x720' "A shrank with it"

# Split A's column, then drag the inner corner: both columns and only A's rows change.
client c win c resizable
WIN_C=$RT/client-c.log
wait_for "$WIN_C" "^enter window$" || fail "window c not focused"
"$CLIENT" snap-drag 700 400 5 50 450 || fail "snap-drag C to top-left corner failed"
wait_size "$WIN_C" '500x360' "C top-left at the resized width"
wait_size "$WIN_A" '500x360' "A bottom-left at the resized width"
resize 450 300 550 200
wait_size "$WIN_C" '600x260' "C resized by its corner"
wait_size "$WIN_A" '600x460' "A follows both edges"
wait_size "$WIN_B" '680x720' "B follows the column edge"

# Stops at the minimum width.
resize 450 200 1279 200
wait_size "$WIN_B" '160x720' "B at the minimum width"
wait_size "$WIN_C" '1120x260' "C stopped by B"

chord logo-down
wait_size "$WIN_C" '400x300' "C restores its floating size"

stop_biome
