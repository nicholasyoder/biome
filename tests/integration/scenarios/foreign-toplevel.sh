# SPDX-License-Identifier: LGPL-3.0-or-later

# wlr-foreign-toplevel-management as a taskbar uses it (Forest's windowlist).
# Task state letters: A activated, M maximized, m minimized, F fullscreen.
TASKS=$RT/client-taskbar.log
start_biome 2
client a win a
has a "^enter window$"

mkfifo "$RT/taskbar.in"
exec 3<> "$RT/taskbar.in"
# Not client(): bash points a function's background job at /dev/null.
"$CLIENT" taskbar < "$RT/taskbar.in" > "$TASKS" 2>&1 &
CLIENT_PIDS+=($!)
has taskbar "^ready$"
# The window mapped before the taskbar connected.
has taskbar "^task a app=biome-test state=A outputs=HEADLESS-[12] parent=-$"

# task_is <title> <state>: the latest state logged for a window
task_is() {
    local i state
    for i in $(seq 100); do
        state=$(sed -n "s/^task $1 .*state=\([^ ]*\) .*/\1/p" "$TASKS" | tail -1)
        [ "$state" = "$2" ] && return
        sleep 0.05
    done
    fail "$3: $1 state is '$state', expected '$2'"
}
task() { echo "$1" >&3; }

client b win b
task_is b A "new window"
task_is a "" "new window"

task "activate a"
task_is a A "activate"
task_is b "" "activate"

task "minimize a"
task_is a m "minimize"
task_is b A "focus after minimize"
task "activate a"
task_is a A "activate a minimized window"
task "minimize a"
task_is a m "second minimize"
task "unminimize a"
task_is a A "unminimize"

task "maximize a"
task_is a AM "maximize"
task "fullscreen a"
task_is a AMF "fullscreen"
task "unfullscreen a"
task_is a AM "unfullscreen"
task "unmaximize a"
task_is a A "unmaximize"
wait_for "$RT/client-a.log" "^toplevel-size 400x300$" || fail "size not restored"

# Outputs follow the window when its monitor goes away.
out=$(sed -n 's/^task a .*outputs=\([^ ]*\) .*/\1/p' "$TASKS" | tail -1)
other=HEADLESS-1
[ "$out" = HEADLESS-1 ] && other=HEADLESS-2
touch "$RT/unplug-$out"
has taskbar "^task a .*outputs=$other "

client c win c dialog
has taskbar "^task c-dialog .*parent=c$"

# Close only asks; the task goes away with the window.
task "close b"
has b "^toplevel-close$"
hasnt taskbar "^task-closed b$"
kill "${CLIENT_PIDS[2]}"
has taskbar "^task-closed b$"
hasnt taskbar "^bad-command"
stop_biome
