# SPDX-License-Identifier: LGPL-3.0-or-later

# Multi-column & multi-row snapping: [Keybindings] thirds/two-thirds actions,
# top-edge maximize-only-when-empty, column-aware outer edges, and 2D seam reflow.
mkdir -p "$XDG_CONFIG_HOME/Biome"
cat > "$XDG_CONFIG_HOME/Biome/Biome.conf" <<'EOF'
[Keybindings]
snap-left-third=LOGO+1
snap-center-third=LOGO+2
snap-right-third=LOGO+3
snap-left-two-thirds=LOGO+4
snap-right-two-thirds=LOGO+5
EOF

chord() { "$CLIENT" vchord "$1" > "$RT/client-vchord.log" || fail "vchord $1 failed"; }
last_size() { sed -n 's/^toplevel-size //p' "$1" | tail -1; }
wait_size() {
    local log=$1 pattern=$2 desc=$3 i
    for i in $(seq 60); do [[ "$(last_size "$log")" =~ ^$pattern$ ]] && return; sleep 0.05; done
    fail "$desc: size is $(last_size "$log"), expected $pattern"
}

start_biome 1

# CSD windows have 0px server borders, so snapped sizes match exact fractions of 1280x720.
client a win a
WIN_A=$RT/client-a.log
wait_for "$WIN_A" "^enter window$" || fail "window a not focused"

# Verify all five explicit multi-column [Keybindings] actions + restore.
chord logo-1
wait_size "$WIN_A" '426x720' "snap-left-third"
chord logo-2
wait_size "$WIN_A" '427x720' "snap-center-third"
chord logo-3
wait_size "$WIN_A" '427x720' "snap-right-third"
chord logo-4
wait_size "$WIN_A" '853x720' "snap-left-two-thirds"
chord logo-5
wait_size "$WIN_A" '854x720' "snap-right-two-thirds"
chord logo-down
wait_size "$WIN_A" '400x300' "restore from two-thirds"

# Empty screen: dragging to top edge maximizes.
"$CLIENT" snap-drag 640 360 640 5 450 || fail "snap-drag A to top edge maximize failed"
wait_size "$WIN_A" '1280x720' "A maximized via top edge on empty screen"
chord logo-down
wait_size "$WIN_A" '400x300' "A restored from maximize"

# Snap A to left half, then drag B to the top-left corner: A resizes into bottom-left.
chord logo-left
wait_size "$WIN_A" '640x720' "A snap left half"

client b win b
WIN_B=$RT/client-b.log
wait_for "$WIN_B" "^enter window$" || fail "window b not focused"
"$CLIENT" snap-drag 700 400 5 50 450 || fail "snap-drag B to top-left corner failed"
wait_size "$WIN_B" '640x360' "B snapped to top-left quarter"
wait_size "$WIN_A" '640x360' "A companion-reflowed to bottom-left quarter"

# Drag C onto the horizontal seam between B and A (x=320, y=360) -> 3 equal rows in left half.
client c win c
WIN_C=$RT/client-c.log
wait_for "$WIN_C" "^enter window$" || fail "window c not focused"
"$CLIENT" snap-drag 700 400 320 360 450 || fail "snap-drag C to horizontal seam failed"
wait_size "$WIN_B" '640x240' "B reflowed to row 0/3"
wait_size "$WIN_C" '640x240' "C snapped to row 1/3"
wait_size "$WIN_A" '640x240' "A reflowed to row 2/3"

# Snap D to right half, then drag E onto the vertical seam at x=640 -> 3 columns,
# keeping A/B/C stacked as 3 rows in column 0/3.
client d win d
WIN_D=$RT/client-d.log
wait_for "$WIN_D" "^enter window$" || fail "window d not focused"
chord logo-right
wait_size "$WIN_D" '640x720' "D snap right half"

client e win e
WIN_E=$RT/client-e.log
wait_for "$WIN_E" "^enter window$" || fail "window e not focused"
"$CLIENT" snap-drag 700 400 640 360 450 || fail "snap-drag E to vertical seam failed"
wait_size "$WIN_B" '426x240' "B narrowed to col 0/3 row 0/3"
wait_size "$WIN_C" '426x240' "C narrowed to col 0/3 row 1/3"
wait_size "$WIN_A" '426x240' "A narrowed to col 0/3 row 2/3"
wait_size "$WIN_E" '427x720' "E snapped to center third"
wait_size "$WIN_D" '427x720' "D reflowed to right third"

# Drag F to the bottom screen edge over the middle column (E): splits E vertically,
# NOT full screen width!
client f win f
WIN_F=$RT/client-f.log
wait_for "$WIN_F" "^enter window$" || fail "window f not focused"
"$CLIENT" snap-drag 700 400 640 715 450 || fail "snap-drag F to bottom of center col failed"
wait_size "$WIN_E" '427x360' "E split to top half of center col"
wait_size "$WIN_F" '427x360' "F snapped to bottom half of center col"

# Drag G to the top screen edge over the middle column: inserts row 0/3 (does NOT maximize).
client g win g
WIN_G=$RT/client-g.log
wait_for "$WIN_G" "^enter window$" || fail "window g not focused"
"$CLIENT" snap-drag 700 400 640 5 450 || fail "snap-drag G to top of center col failed"
wait_size "$WIN_G" '427x240' "G inserted at row 0/3 of center col"
wait_size "$WIN_E" '427x240' "E reflowed to row 1/3 of center col"
wait_size "$WIN_F" '427x240' "F reflowed to row 2/3 of center col"

# Drag H to the outer right screen edge -> inserts 4th column on the right (320px wide).
client h win h
WIN_H=$RT/client-h.log
wait_for "$WIN_H" "^enter window$" || fail "window h not focused"
"$CLIENT" snap-drag 700 400 1275 360 450 || fail "snap-drag H to right edge failed"
wait_size "$WIN_H" '320x720' "H inserted as col 3/4"
wait_size "$WIN_D" '320x720' "D reflowed to col 2/4"
wait_size "$WIN_G" '320x240' "G narrowed to col 1/4 row 0/3"

stop_biome
