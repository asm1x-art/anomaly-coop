#!/bin/bash
# In-game check of the hands layer without a video card (task 16): one game under Wine/Xvfb with -null_render loads a
# save offline; zz_hands_test.script (copied into the stand) runs hud_hands_selftest with an AK-74 and a pistol in
# the hands and quits. Prints the "hud_hands" lines of the log.
#   tools/hands/run_stand.sh <stand dir> <exe> [save=bench_esc]
# <stand dir>: bin/ (exe copied, the rest linked to a game), db -> the game's db, gamedata/ (linked, configs and
# scripts as folders of links plus hud_hands.ltx and the test script), appdata_hands/ with the save, fsgame.ltx.
set -u
S=${1:?stand dir}; EXE=$(realpath "${2:?exe}"); SAVE=${3:-bench_esc}
HERE=$(cd "$(dirname "$0")" && pwd)
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-harness} WINEDEBUG=-all ALSOFT_DRIVERS=null DISPLAY=${HANDS_DISPLAY:-:89}
cd "$S" || exit 1
cp -f "$EXE" bin/AnomalyDX11.exe
cp -f "$HERE/zz_hands_test.script" gamedata/scripts/
cp -f "${LTX:-$HERE/../../gamedata/configs/hud_hands.ltx}" gamedata/configs/hud_hands.ltx # LTX: another one to try
rm -rf appdata_hands/logs
pgrep -f "Xvfb $DISPLAY" >/dev/null || { Xvfb "$DISPLAY" -screen 0 1024x768x24 >/dev/null 2>&1 & sleep 1; }
timeout 900 wine bin/AnomalyDX11.exe -fsltx fsgame.ltx -null_render -start "server($SAVE/single/alife/load)" \
	"client(localhost)" > wine.log 2>&1
echo "exit $?"
wineserver -k 2>/dev/null
grep -h "hud_hands\|FATAL\|^! " appdata_hands/logs/*.log | grep -v "^! \[" | head -400
