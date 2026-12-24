# SPDX-License-Identifier: LGPL-3.0-or-later

# Built-in window actions, live [Keybindings] reload, and Super+drag.
PORTAL="$(dirname "$CLIENT")/biome_portal_test"
WIN=$RT/client-win.log
chord() { "$CLIENT" vchord "$1" > "$RT/client-vchord.log" || fail "vchord $1 failed"; }
# Decoration sizes vary by theme, so sizes are matched loosely.
last_size() { sed -n 's/^toplevel-size //p' "$WIN" | tail -1; }
wait_size() {
    local i
    for i in $(seq 60); do [[ "$(last_size)" =~ ^$1$ ]] && return; sleep 0.05; done
    fail "$2: size is $(last_size), expected $1"
}
start_biome 1
client win win a ssd
wait_for "$WIN" "^enter window$" || fail "window not focused"

chord logo-left
wait_size '6[0-9][0-9]x[67][0-9][0-9]' "snap left"
chord logo-up
wait_size '12[0-9][0-9]x[67][0-9][0-9]' "maximize"
chord logo-down
wait_size '400x300' "restore"
grep -Eq '^key 10[3568]$' "$WIN" && fail "a bound key leaked to the window"

# Alt+Space opens the modal window menu; again closes it.
chord alt-space
"$CLIENT" vkey 30 > /dev/null || fail "vkey failed"
grep -qx "key 30" "$WIN" && fail "window menu did not open"
chord alt-space
"$CLIENT" vkey 30 > /dev/null || fail "vkey failed"
wait_for "$WIN" "^key 30$" || fail "window menu did not close"

# Super+drag never reaches the window and isn't a Super tap.
"$PORTAL" watch > "$RT/client-portal-watch.log" 2>&1 &
CLIENT_PIDS+=($!)
wait_for "$RT/client-portal-watch.log" "^ready$" || fail "portal watcher not ready"
"$CLIENT" super-drag right || fail "super-drag right failed"
wait_size '500x350' "super+right-drag resize"
"$CLIENT" super-drag left || fail "super-drag left failed"
grep -q "^pointer-button" "$WIN" && fail "Super+drag button leaked to the window"
grep -q "activated /s/watch tap" "$RT/client-portal-watch.log" && fail "Super+drag fired the Super tap"
chord logo-tap
wait_for "$RT/client-portal-watch.log" "^activated /s/watch tap" || fail "Super tap broken after a drag"

# With a panel focused no window is active: the key goes to the panel.
client top layer top exclusive
TOP_PID=${CLIENT_PIDS[-1]}
wait_for "$RT/client-top.log" "^enter HEADLESS-1$" || fail "panel did not get focus"
chord alt-f4
wait_for "$RT/client-top.log" "^key 62$" || fail "Alt+F4 not forwarded to the panel"
grep -q "toplevel-close" "$WIN" && fail "Alt+F4 closed the window behind a focused panel"
kill "$TOP_PID"; wait "$TOP_PID" 2>/dev/null
for i in $(seq 100); do [ "$(grep -cx 'enter window' "$WIN")" -ge 2 ] && break; sleep 0.05; done

# Rebinding applies live.
mkdir -p "$XDG_CONFIG_HOME/Biome"
printf '[Keybindings]\nsnap-left=\nclose=LOGO+left\n' > "$XDG_CONFIG_HOME/Biome/Biome.conf"
sleep 1
chord alt-f4
wait_for "$WIN" "^key 62$" || fail "unbound Alt+F4 not forwarded"
grep -q "toplevel-close" "$WIN" && fail "Alt+F4 still closes after rebinding"
chord logo-left
wait_for "$WIN" "^toplevel-close$" || fail "rebound close did not run"
stop_biome
