# SPDX-License-Identifier: LGPL-3.0-or-later

start_biome 1
"$CLIENT" presentation > "$RT/client-pres.log" || fail "presentation client failed"
grep -qx "presentation version=2 clock=monotonic" "$RT/client-pres.log" || fail "bad presentation global/clock_id"
grep -qx "superseded discarded" "$RT/client-pres.log" || fail "superseded commit not discarded"
grep -qx "shown sync_output HEADLESS-1" "$RT/client-pres.log" || fail "missing sync_output"
grep -Eq "^shown presented sec=[0-9]+ nsec=[0-9]+ refresh=[0-9]+$" "$RT/client-pres.log" ||
    fail "missing presented event"
stop_biome
