# SPDX-License-Identifier: LGPL-3.0-or-later

start_biome 1
client a win a remap
client b win b ssd
wait_for "$RT/client-a.log" ready || fail "window a not remapped"
wait_for "$RT/client-b.log" ready || fail "window b not mapped"
grep -q "decoration server-side" "$RT/client-b.log" || fail "window b not server-decorated"
stop_biome
