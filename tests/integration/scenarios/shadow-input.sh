# SPDX-License-Identifier: LGPL-3.0-or-later

# The pointer goes through a window's shadow to the window below.
mkdir -p "$RT/cfg/Biome" "$RT/themes/shadow"
printf '[General]\nname=Shadow\n' > "$RT/themes/shadow/theme.conf"
echo '#biomeFrame { qproperty-shadowBlur: 64; qproperty-shadowColor: black; }' > "$RT/themes/shadow/biome.css"
printf '[Theme]\ndir=%s\nname=shadow\n[Outputs]\nHEADLESS-1\\scale=1\nHEADLESS-1\\mode=1280x720@60\n' \
    "$RT/themes" > "$RT/cfg/Biome/Biome.conf"
start_biome 1
client below win below ssd
has below ready
"$CLIENT" vchord logo-up > /dev/null || fail "vchord failed"

mkfifo "$RT/ctl"
"$(dirname "$CLIENT")/biome_pixel_client" 160 100 ssd < "$RT/ctl" > "$RT/client-above.log" 2>&1 &
CLIENT_PIDS+=($!)
exec 3> "$RT/ctl"
has above "^ready$"
# From the center to where its left edge is 20 px right of it.
"$CLIENT" super-drag left > /dev/null || fail "super-drag failed"
: > "$RT/client-below.log"
"$CLIENT" vptr - > /dev/null || fail "vptr failed"
has below "pointer-(enter|motion)"
exec 3>&-
stop_biome
