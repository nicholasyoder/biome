# SPDX-License-Identifier: LGPL-3.0-or-later

# Among same-layer exclusive panels, the oldest (first-created) surface wins
# shared corners, matching sway. Destroying and recreating it yields the corner
# to the remaining panel.
start_biome 1

# Top panel (30 px) created first on 1280x720 output -> owns top-left corner.
client top panel top 30
TOP_PID=${CLIENT_PIDS[-1]}
has top "^configure 1280x30$"

# Left panel (40 px) created second -> yields the top-left 30 px to top panel.
client left panel left 40
has left "^configure 40x690$"
hasnt top "^configure 1240x30$"

# Destroy top panel -> left panel expands into the corner (full 720 px height).
kill "$TOP_PID" 2>/dev/null
wait "$TOP_PID" 2>/dev/null || true
has left "^configure 40x720$"

# Recreate top panel -> now newer than left, so left keeps the corner and top
# shrinks to 1240 px width.
client top2 panel top 30
has top2 "^configure 1240x30$"
last_left=$(grep -E "^configure " "$RT/client-left.log" | tail -1)
[ "$last_left" = "configure 40x720" ] || fail "left panel lost corner: $last_left"

stop_biome
