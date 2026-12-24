# SPDX-License-Identifier: LGPL-3.0-or-later

start_biome 2
client win win a ssd
client panel panel
wait_for "$RT/client-win.log" ready || fail "window a not mapped"
wait_for "$RT/client-panel.log" ready || fail "panel not mapped"

# Rate-limit GL_CONTEXT_LOST bursts (50 emitted -> at most 5 logged).
touch "$RT/spam-gl-lost"
wait_for "$RT/biome.log" "SHIM: spammed gl lost" || fail "gl lost spam did not run"
gl_lines=$(grep -c "GL_CONTEXT_LOST" "$RT/biome.log")
[ "$gl_lines" -eq 5 ] || fail "expected 5 GL_CONTEXT_LOST lines, got $gl_lines"

# Trigger GPU reset with one transient autocreate failure to exercise retry backoff.
touch "$RT/fail-next-renderer"
touch "$RT/renderer-lost"
wait_for "$RT/biome.log" "Retrying renderer recreation" || fail "retry not scheduled"
wait_for "$RT/biome.log" "Renderer re-created after GPU reset" || fail "renderer not recreated"
grep -q "suppressed 45 GPU context-lost log messages" "$RT/biome.log" || fail "suppressed count not flushed"

# Compositor continues mapping and decorating new windows on the new renderer.
client win2 win b ssd
wait_for "$RT/client-win2.log" ready || fail "window b not mapped after recovery"
grep -q "decoration server-side" "$RT/client-win2.log" || fail "window b not server-decorated"

# A second GPU reset confirms events.lost was re-attached to the new renderer.
touch "$RT/renderer-lost"
wait_for "$RT/biome.log" "SHIM: emitted renderer lost" || fail "second reset not emitted"
deadline=$(( $(date +%s%N) / 1000000 + 5000 ))
while [ "$(grep -c "Renderer re-created after GPU reset" "$RT/biome.log")" -lt 2 ]; do
    [ "$(( $(date +%s%N) / 1000000 ))" -ge "$deadline" ] && fail "second renderer recovery did not complete"
    sleep 0.05
done

stop_biome
