# SPDX-License-Identifier: LGPL-3.0-or-later

# Client buffers must reach the screen pixel for pixel at every scale, wherever
# the window ends up, and a maximized one must leave no gap at the screen edges.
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
}

bad=0
# Divides evenly at every scale tested.
printf '[Outputs]\nHEADLESS-1\\scale=%s\nHEADLESS-1\\mode=2100x1260@60\n' "$scale" > "$CONF"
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
    chord logo-right; check snapped-right
    chord logo-up;    check maximized
    grep -q "^maximized exact .* end 2100,1260$" "$LOG" ||
        { echo "scale $scale $window: gap: $(grep '^maximized ' "$LOG")"; bad=1; }
    exec 3>&-
    wait "$pid"
done
stop_biome
[ "$bad" = 0 ] || fail "windows were resampled or left a gap"
