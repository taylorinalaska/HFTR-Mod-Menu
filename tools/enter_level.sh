#!/bin/bash
# Drives a freshly launched game (hfctl launch) from the title screen into the last save.
# Keys are injected through the engine's input system (hfctl input key ...), so no window focus is
# taken; the game log is the progress signal. Do NOT use `loadLastSave` / Game.QuickLoad() for this:
# issued outside a level they wedge the game until its watchdog kills it.
cd "$(dirname "$0")/.."
H=build/hfctl.exe
L="$(cygpath -u "${HF_GAME_DIR:-C:/Program Files (x86)/Steam/steamapps/common/Homefront_The_Revolution}")/Game.log"
sleep 10
for i in 1 2 3 4 5; do grep -a -q signedIn "$L" && break; $H input key enter >/dev/null; sleep 8; done
grep -a -q signedIn "$L" || { echo "never got past the title screen"; exit 1; }
sleep 3
$H input key enter >/dev/null                      # "Resume" is the default main-menu entry
for i in $(seq 1 40); do grep -a -q "SinglePlayer" "$L" && break; sleep 2; done
grep -a -q "SinglePlayer" "$L" || { echo "level load did not start"; exit 1; }
# wait until the level is up (entity count jumps from the ~575 of the front end to thousands)
for i in $(seq 1 60); do n=$($H ent count 2>/dev/null | head -1 | cut -d= -f2); [ "${n:-0}" -gt 1500 ] && break; sleep 2; done
sleep 4
# a save made mid-cutscene resumes inside it: the view is then a camera entity, not the player
if ! $H player 2>/dev/null | grep -q "view_entity=.* Dude"; then
  $H input key space press >/dev/null; sleep 2.5; $H input key space release >/dev/null   # hold Space to skip
  sleep 6
fi
# The open world is hostile and tests leave the player standing around: make the session safe.
# (Saves are restored by `hfctl close`, so none of this reaches the real save.)
[ -n "$HF_NO_SAFE" ] || $H devmode on >/dev/null
[ -n "$HF_NO_SAFE" ] || $H god on >/dev/null
[ -n "$HF_NO_SAFE" ] || $H aiignore on >/dev/null
$H player | head -4
$H player | grep view
