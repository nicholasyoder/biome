# SPDX-License-Identifier: LGPL-3.0-or-later

# Client buffers must reach the screen pixel for pixel at every scale, wherever
# the window ends up, and a maximized one must leave no gap at the screen edges.
# So must Biome's own frame, outline included, and its switcher and window menu.
# The sizes cover each rounding case at quarter scales; tiled windows don't
# depend on them, only on the decoration.
if [ -z "${SHARPNESS_SCALE:-}" ]; then
    # Each scale in its own biome and session bus, side by side.
    pids=()
    for scale in 1 1.25 1.5 1.75 2; do
        SHARPNESS_SCALE=$scale dbus-run-session -- "$0" "$BIOME" "$CLIENT" "$SHIM" "$SCENARIO" &
        pids+=($!)
    done
    bad=0
    for pid in "${pids[@]}"; do wait "$pid" || bad=1; done
    [ "$bad" = 0 ] || fail "see above"
    return
fi

scale=$SHARPNESS_SCALE
PIXELS="$(dirname "$CLIENT")/biome_pixel_client"
CONF=$RT/cfg/Biome/Biome.conf
mkdir -p "$RT/cfg/Biome"

last_size() { sed -n 's/^toplevel-size //p' "$1" | tail -1; }
# chord <name>: run it and wait for the window's new size
chord() {
    local before=$(last_size "$LOG") i
    "$CLIENT" vchord "$1" > /dev/null || fail "vchord $1 failed"
    for i in $(seq 60); do [ "$(last_size "$LOG")" != "$before" ] && return; sleep 0.05; done
    fail "scale $scale: $1 did not resize the window"
}
check() {
    echo "check $1" >&3
    wait_for "$LOG" "^$1 (in)?exact" 10 || fail "scale $scale: no result for $1"
    grep -q "^$1 exact" "$LOG" || { echo "scale $scale $window: $(grep "^$1 " "$LOG")"; bad=1; }
    case $window in *ssd)
        wait_for "$LOG" "^$1 frame " || fail "scale $scale: no frame result for $1"
        grep -q "^$1 frame exact" "$LOG" || { echo "scale $scale $window: $(grep "^$1 frame" "$LOG")"; bad=1; }
    esac
}

overlay() {
    echo "$1" >&3
    wait_for "$LOG" "^$1 overlay" 10 || fail "scale $scale: no result for the $1"
    grep -q "^$1 overlay exact" "$LOG" || { echo "scale $scale $window: $(grep "^$1 overlay" "$LOG")"; bad=1; }
}

bad=0
# Flat colours, known to pixel_client. Lengths that are multiples of 4 are whole
# pixels at quarter scales, so Qt blends nothing itself; the strips' own sizes are not.
mkdir -p "$RT/themes/flat"
printf '[General]\nname=Flat\n' > "$RT/themes/flat/theme.conf"
cat > "$RT/themes/flat/biome.css" <<'EOF'
QWidget#biomeTitlebar, biome_decoration--DecorationBorder { background: #00ff00; border: 0px solid #0000ff; }
QWidget#biomeTitlebar { border-width: 4px 4px 0px 4px; }
QLabel#biomeTitle { color: transparent; max-height: 12px; }
QToolButton#biomeTitleIcon { max-width: 0px; max-height: 0px; border: none; }
QWidget#biomeBorderLeft { min-width: 7px; border-left-width: 4px; }
QWidget#biomeBorderRight { min-width: 7px; border-right-width: 4px; }
QWidget#biomeBorderBottom { min-height: 7px; border-width: 0px 4px 4px 4px; }
biome_decoration--DecorationButton {
    background: #ff0000; border: none; padding: 0px; margin: 4px 4px 3px 4px;
    min-width: 12px; max-width: 12px; min-height: 12px; max-height: 12px;
}
#biomeSwitcherRoot, #biomeSwitcherHighlightRoot, #biomeMenuRoot { background: transparent; }
QFrame#biomeSwitcherPanel { background: #ff00ff; border: none; padding: 100px 5px 5px 200px; }
QToolButton#biomeSwitcherIcon {
    background: #ffff00; border: none; padding: 0px; margin: 0px; qproperty-iconSize: 0px 0px;
    min-width: 12px; max-width: 12px; min-height: 12px; max-height: 12px;
}
QLabel#biomeSwitcherTitleLabel { color: transparent; }
QFrame#biomeSwitcherHighlight { border: 4px solid #ffff00; }
QMenu { background: #ff00ff; border: none; padding: 0px; margin: 0px; }
QMenu::item { color: #ff00ff; background: #ff00ff; height: 22px; width: 201px; padding: 0px; margin: 0px; border: none; }
QMenu::separator { background: #ffff00; height: 4px; margin: 0px; }
QMenu::right-arrow, QMenu::indicator { image: none; width: 0px; height: 0px; }
#biomeFrame[biomeMaximized="true"] QWidget#biomeTitlebar { border: none; }
#biomeFrame[biomeMaximized="true"] biome_decoration--DecorationBorder { min-width: 0px; min-height: 0px; border: none; }
EOF
# Divides evenly at every scale tested.
printf '[Theme]\ndir=%s\nname=flat\n[Outputs]\nHEADLESS-1\\scale=%s\nHEADLESS-1\\mode=2100x1260@60\n' \
    "$RT/themes" "$scale" > "$CONF"
start_biome 1
windows=("400 300 csd" "401 301 ssd" "402 302 csd" "403 303 ssd")
case $scale in 1|2) windows=("401 301 ssd") ;; esac
for window in "${windows[@]}"; do
    LOG=$RT/client-pixels-$scale-${window// /-}.log
    mkfifo "$RT/ctl"
    "$PIXELS" $window < "$RT/ctl" > "$LOG" 2>&1 &
    pid=$!
    CLIENT_PIDS+=($pid)
    exec 3> "$RT/ctl"
    rm "$RT/ctl"
    wait_for "$LOG" "^ready$" || fail "scale $scale: window not mapped"
    check opened
    "$CLIENT" super-drag left || fail "super-drag failed"
    check moved
    chord logo-left;  check snapped-left
    chord logo-down;  check restored
    mkfifo "$RT/hold"
    "$CLIENT" vchord alt-tab-hold < "$RT/hold" > /dev/null &
    hold_pid=$!
    exec 4> "$RT/hold"
    rm "$RT/hold"
    overlay switcher
    exec 4>&-
    wait "$hold_pid" || fail "alt-tab-hold failed"
    chord logo-right; check snapped-right
    chord logo-up;    check maximized
    grep -q "^maximized exact .* end 2100,1260$" "$LOG" ||
        { echo "scale $scale $window: gap: $(grep '^maximized ' "$LOG")"; bad=1; }
    # Floating again, so that the menu's position varies. It closes with the window.
    chord logo-down
    "$CLIENT" vchord alt-space > /dev/null || fail "vchord alt-space failed"
    overlay menu
    exec 3>&-
    wait "$pid"
done
stop_biome
[ "$bad" = 0 ] || fail "windows were resampled or left a gap"
