# SPDX-License-Identifier: LGPL-3.0-or-later

# ext-data-control-v1 clipboard + primary selection transfer and clear,
# while keeping legacy zwlr_data_control_manager_v1 advertised.
start_biome 1
client watch dc-watch
wait_for "$RT/client-watch.log" "^watching$" || fail "dc-watch did not start"
grep -qx "globals ext=1 wlr=2" "$RT/client-watch.log" || fail "expected ext=1 and legacy wlr=2 data-control globals"
grep -qx "selection null" "$RT/client-watch.log" || fail "missing initial selection null"
grep -qx "primary null" "$RT/client-watch.log" || fail "missing initial primary null"
client set1 dc-set clipboard hello-ext
wait_for "$RT/client-set1.log" "^serving$" || fail "clipboard source did not start"
wait_for "$RT/client-watch.log" "^selection hello-ext$" || fail "clipboard transfer failed"
wait_for "$RT/client-set1.log" "^sent text/plain;charset=utf-8$" || fail "source did not log send"
client set2 dc-set primary hello-primary
wait_for "$RT/client-set2.log" "^serving$" || fail "primary source did not start"
wait_for "$RT/client-watch.log" "^primary hello-primary$" || fail "primary transfer failed"
grep -qx "cancelled" "$RT/client-set1.log" && fail "setting primary cancelled clipboard source"
"$CLIENT" dc-set clipboard clear > "$RT/client-clear.log" || fail "clipboard clear failed"
wait_for "$RT/client-set1.log" "^cancelled$" || fail "clipboard clear did not cancel source"
for i in $(seq 100); do [ "$(grep -cx 'selection null' "$RT/client-watch.log")" -ge 2 ] && break; sleep 0.05; done
[ "$(grep -cx 'selection null' "$RT/client-watch.log")" -ge 2 ] || fail "watcher did not see selection cleared"
# Teardown with live data-control devices and an active primary selection.
stop_biome
