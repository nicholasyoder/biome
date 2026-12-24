# SPDX-License-Identifier: LGPL-3.0-or-later

# ext-workspace ids are the org.biome.Workspaces numbers.
start_biome 1
"$CLIENT" workspaces 2 > "$RT/client-ws.log" || fail "workspace client failed"
head -4 "$RT/client-ws.log" | grep -qx "workspace id=0 name=1 active" || fail "workspace 0 not first/active"
grep -qx "workspace id=3 name=4" "$RT/client-ws.log" || fail "workspace 3 missing"
sed -n '/after-activate/,$p' "$RT/client-ws.log" | grep -qx "workspace id=2 name=3 active" ||
    fail "activate did not switch to workspace 2"
stop_biome
