# SPDX-License-Identifier: LGPL-3.0-or-later

# Virtual keyboard + virtual pointer with a physical (shim) keyboard present,
# including seat-keyboard restoration, output-mapped pointer + unplug, and teardown.
start_biome 2
client win win a
wait_for "$RT/client-win.log" "enter window" || fail "window not focused"
"$CLIENT" vkey 30 > "$RT/client-vkey.log" || fail "vkey failed"
wait_for "$RT/client-win.log" "^key 30" || fail "virtual key not delivered"
# Physical keyboard must still work after the virtual keyboard disconnects.
touch "$RT/key-30"
for i in $(seq 100); do [ "$(grep -c '^key 30' "$RT/client-win.log")" -ge 2 ] && break; sleep 0.05; done
[ "$(grep -c '^key 30' "$RT/client-win.log")" -ge 2 ] || fail "physical keyboard lost after virtual keyboard disconnect"
# Virtual pointer events on the output where the window mapped.
wait_for "$RT/client-win.log" "^surface-enter HEADLESS" || fail "window output unknown"
win_out=$(sed -n 's/^surface-enter //p' "$RT/client-win.log" | tail -1)
other_out=HEADLESS-1
[ "$win_out" = HEADLESS-1 ] && other_out=HEADLESS-2
"$CLIENT" vptr "$win_out" > "$RT/client-vptr1.log" || fail "vptr failed"
wait_for "$RT/client-win.log" "^pointer-enter window" || fail "virtual pointer enter missing"
wait_for "$RT/client-win.log" "^pointer-motion" || fail "virtual pointer motion missing"
wait_for "$RT/client-win.log" "^pointer-button 272 pressed" || fail "virtual pointer press missing"
wait_for "$RT/client-win.log" "^pointer-button 272 released" || fail "virtual pointer release missing"
wait_for "$RT/client-win.log" "^pointer-axis 0" || fail "virtual pointer axis missing"
# Virtual pointer mapped to the other output survives unplugging it; teardown with live virtual devices.
client vptr2 vptr "$other_out" hold
wait_for "$RT/client-vptr2.log" "vptr-done" || fail "vptr2 not ready"
client vkey2 vkey 30 hold
wait_for "$RT/client-vkey2.log" "vkey-done" || fail "vkey2 not ready"
touch "$RT/unplug-$other_out"
wait_for "$RT/client-vptr2.log" "vptr-after-unplug" || fail "vptr2 did not survive output unplug"
stop_biome
# Keyboardless startup (no shim): window maps before any keyboard exists,
# then a virtual keyboard attaches and types into it.
WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=pixman \
    WLR_LIBINPUT_NO_DEVICES=1 "$BIOME" > "$RT/biome.log" 2>&1 &
BIOME_PID=$!
wait_for "$RT/biome.log" "Running Biome on WAYLAND_DISPLAY=" 10 || fail "keyboardless biome did not start"
export WAYLAND_DISPLAY=$(sed -n 's/.*Running Biome on WAYLAND_DISPLAY=//p' "$RT/biome.log" | head -1)
client win2 win a
wait_for "$RT/client-win2.log" ready || fail "window not mapped keyboardless"
"$CLIENT" vkey 30 > "$RT/client-vkey-nokb.log" || fail "vkey keyboardless failed"
wait_for "$RT/client-win2.log" "enter window" || fail "keyboardless window never got enter"
wait_for "$RT/client-win2.log" "^key 30" || fail "keyboardless virtual key not delivered"
"$CLIENT" vptr - > "$RT/client-vptr-any.log" || fail "unmapped vptr failed"
wait_for "$RT/client-win2.log" "^pointer-button 272 released" || fail "unmapped virtual pointer click missing"
stop_biome
