# SPDX-License-Identifier: LGPL-3.0-or-later

start_biome 1
"$CLIENT" power off || fail "power off"
client lock lock
wait_for "$RT/client-lock.log" locked 3 || fail "locked never sent with outputs off"
"$CLIENT" power on || fail "power on"
stop_biome
