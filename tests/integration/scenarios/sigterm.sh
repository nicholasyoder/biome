# SPDX-License-Identifier: LGPL-3.0-or-later

start_biome 2
client win win a
client panel panel
wait_for "$RT/client-win.log" ready || fail "window not mapped"
wait_for "$RT/client-panel.log" ready || fail "panel not configured"
client lock lock
wait_for "$RT/client-lock.log" locked || fail "not locked"
stop_biome
