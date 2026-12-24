# SPDX-License-Identifier: LGPL-3.0-or-later

# 1: Unconfigured outputs pick EDID-DPI default scales without writing Biome.conf:
# - HEADLESS-1 (27" 4K external, 96 DPI target) -> 1.75
# - eDP-1 (14" 2880x1800 internal, 105.6 DPI target) -> 2.25
# - HDMI-A-1 (lying 4K TV 160x90 mm) -> 1.00
# - DP-1 (27" 1440p desktop, 109 DPI < 1.20 deadzone) -> 1.00
export BIOME_SHIM_OUTPUT_EDID="HEADLESS-1=3840x2160@597x336,HEADLESS-2=2880x1800@302x189:eDP-1,HEADLESS-3=3840x2160@160x90:HDMI-A-1,HEADLESS-4=2560x1440@597x336:DP-1"
start_biome 4
"$CLIENT" output-mgmt scales > "$RT/client-scales1.log" || fail "output-mgmt scales 1 failed"
grep -qx "head HEADLESS-1 enabled=1 scale=1.75" "$RT/client-scales1.log" ||
    fail "27in 4K external did not auto-scale to 1.75"
grep -qx "head eDP-1 enabled=1 scale=2.25" "$RT/client-scales1.log" ||
    fail "14in 2880x1800 internal did not auto-scale to 2.25"
grep -qx "head HDMI-A-1 enabled=1 scale=1.00" "$RT/client-scales1.log" ||
    fail "lying 160x90mm TV did not stay at 1.00"
grep -qx "head DP-1 enabled=1 scale=1.00" "$RT/client-scales1.log" ||
    fail "27in 1440p desktop did not stay at 1.00"
[ ! -e "$RT/cfg/Biome/Biome.conf" ] || fail "startup auto-scale unexpectedly wrote Biome.conf"
stop_biome

# 2: Output entry with other keys (no scale key) still auto-scales; explicit
# wlr-output-management-v1 apply persists scale=1 and overrides auto-scale on restart.
export BIOME_SHIM_OUTPUT_EDID="HEADLESS-1=3840x2160@597x336"
mkdir -p "$RT/cfg/Biome"
printf '[Outputs]\nHEADLESS-1\\adaptive_sync=false\n' > "$RT/cfg/Biome/Biome.conf"
start_biome 1
"$CLIENT" output-mgmt scales > "$RT/client-scales2.log" || fail "output-mgmt scales 2 failed"
grep -qx "head HEADLESS-1 enabled=1 scale=1.75" "$RT/client-scales2.log" ||
    fail "output with unrelated config key did not auto-scale to 1.75"

"$CLIENT" output-mgmt set-scale HEADLESS-1 1.0 > "$RT/client-setscale.log" || fail "set-scale failed"
grep -qx "apply succeeded" "$RT/client-setscale.log" || fail "set-scale did not succeed"
grep -q 'HEADLESS-1\\scale=1$' "$RT/cfg/Biome/Biome.conf" ||
    fail "Biome.conf did not persist HEADLESS-1 scale=1"
stop_biome

start_biome 1
"$CLIENT" output-mgmt scales > "$RT/client-scales3.log" || fail "output-mgmt scales 3 failed"
grep -qx "head HEADLESS-1 enabled=1 scale=1.00" "$RT/client-scales3.log" ||
    fail "persisted scale=1 was overridden by auto-scale on restart"
stop_biome
