#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Runs one headless biome scenario (scenarios/<name>.sh) with the helpers below.
# Usage (under dbus-run-session): run.sh <biome> <client> <shim.so> <scenario>
set -u

BIOME=$1 CLIENT=$2 SHIM=$3 SCENARIO=$4

RT=$(mktemp -d /tmp/biome-itest.XXXXXX)
chmod 700 "$RT"
mkdir -p "$RT/cfg"
export XDG_RUNTIME_DIR=$RT XDG_CONFIG_HOME=$RT/cfg
unset WAYLAND_DISPLAY DISPLAY
ulimit -c 0

BIOME_PID=
CLIENT_PIDS=()

cleanup() {
    for p in "${CLIENT_PIDS[@]}"; do kill "$p" 2>/dev/null; done
    [ -n "$BIOME_PID" ] && kill -9 "$BIOME_PID" 2>/dev/null
    if [ "${KEEP:-0}" = 1 ]; then echo "logs kept in $RT"; else rm -rf "$RT"; fi
}
trap cleanup EXIT

fail() {
    echo "FAIL: $*"
    echo "--- biome.log (tail)"
    tail -n 40 "$RT/biome.log" 2>/dev/null
    for f in "$RT"/client-*.log; do [ -e "$f" ] && { echo "--- $f"; cat "$f"; }; done
    exit 1
}

# wait_for <file> <regex> [timeout seconds]
wait_for() {
    local deadline=$(( $(date +%s%N) / 1000000 + ${3:-5} * 1000 ))
    while ! grep -Eq "$2" "$1" 2>/dev/null; do
        [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && return 1
        sleep 0.05
    done
}

# start_biome <outputs> [biome args...]
start_biome() {
    local outputs=$1; shift
    LD_PRELOAD=$SHIM WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=$outputs WLR_RENDERER=pixman \
        WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" "$@" > "$RT/biome.log" 2>&1 &
    BIOME_PID=$!
    wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "biome did not start"
    export WAYLAND_DISPLAY=$(sed -n 's/.*Running Biome on WAYLAND_DISPLAY=//p' "$RT/biome.log" | head -1)
}

# client <name> <args...>: background client logging to client-<name>.log
client() {
    local name=$1; shift
    "$CLIENT" "$@" > "$RT/client-$name.log" 2>&1 &
    CLIENT_PIDS+=($!)
}

# Exit biome with SIGTERM; teardown must not abort.
stop_biome() {
    kill -0 "$BIOME_PID" 2>/dev/null || fail "biome died"
    kill -TERM "$BIOME_PID"
    local i
    for i in $(seq 100); do kill -0 "$BIOME_PID" 2>/dev/null || break; sleep 0.1; done
    wait "$BIOME_PID"
    local status=$?
    BIOME_PID=
    [ "$status" = 0 ] || fail "biome exited with $status after SIGTERM"
}

# pen <command>...: run shim tablet commands (see run_pen_command in shim.c)
pen() {
    printf '%s\n' "$@" > "$RT/pen.tmp"
    mv "$RT/pen.tmp" "$RT/pen"
    local i
    for i in $(seq 100); do [ -e "$RT/pen" ] || break; sleep 0.05; done
    [ ! -e "$RT/pen" ] || fail "pen commands not consumed: $*"
    sleep 0.1
}

# has <client> <regex>: a line that must arrive (soon)
has() { wait_for "$RT/client-$1.log" "$2" || fail "$1: missing '$2'"; }
hasnt() { ! grep -Eq "$2" "$RT/client-$1.log" || fail "$1: unexpected '$2'"; }

SCENARIO_FILE=$(dirname "$0")/scenarios/$SCENARIO.sh
[ -f "$SCENARIO_FILE" ] || { echo "unknown scenario $SCENARIO"; exit 2; }
. "$SCENARIO_FILE"
echo "PASS: $SCENARIO"
