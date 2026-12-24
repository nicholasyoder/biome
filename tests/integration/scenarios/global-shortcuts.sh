# SPDX-License-Identifier: LGPL-3.0-or-later

# org.freedesktop.impl.portal.GlobalShortcuts: wire signatures, properties,
# bind policy, collisions, Close, caller-disconnect cleanup, and live signals.
PORTAL="$(dirname "$CLIENT")/biome_portal_test"
start_biome 1
"$PORTAL" suite > "$RT/client-portal-suite.log" 2>&1 || fail "portal suite failed"
grep -qx "portal-suite-ok" "$RT/client-portal-suite.log" || fail "portal suite incomplete"

client win win a
wait_for "$RT/client-win.log" "^enter window$" || fail "window not focused"
"$PORTAL" watch > "$RT/client-portal-watch.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-portal-watch.log" "^ready$" || fail "portal watcher not ready"

"$CLIENT" vchord ctrl-alt-k > "$RT/client-vchord1.log" || fail "vchord ctrl-alt-k failed"
wait_for "$RT/client-portal-watch.log" "^activated /s/watch chord token=yes$" ||
    fail "CTRL+ALT+k did not emit Activated with activation_token"
wait_for "$RT/client-portal-watch.log" "^deactivated /s/watch chord$" ||
    fail "CTRL+ALT+k did not emit Deactivated"
grep -qx "key 37" "$RT/client-win.log" && fail "bound shortcut key leaked to focused window"

"$CLIENT" vchord logo-tap > "$RT/client-vchord2.log" || fail "vchord logo-tap failed"
wait_for "$RT/client-portal-watch.log" "^activated /s/watch tap token=yes$" ||
    fail "bare LOGO tap did not emit Activated with activation_token"
wait_for "$RT/client-portal-watch.log" "^deactivated /s/watch tap$" ||
    fail "bare LOGO tap did not emit Deactivated"

stop_biome
