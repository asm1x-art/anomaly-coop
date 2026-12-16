#!/bin/bash
# Save bench (task 8, new save system): one game without a video card (-null_render, Wine, Xvfb) loads a save offline
# and plays [coop_bot_savebench] (mod_system_coop.ltx): three saves, "load" of a damaged and of an older-version
# save (both must be refused with a reason, the game goes on), a level change, a save, quit. Then the save and load
# times, the files' sizes and the refusals from the log.
#
#   tools/saves/bench.sh <tag> <exe> <parts: true|false> [save to load, default bench_esc]
#
# Like tools/loading/bench.sh: game folder $G (bin_load/, appdata_load/, fsgame_load.ltx), saves from $SAVE_DIR.
# [save_format] parts is set in $G/gamedata/configs/mod_system_coop.ltx for the run (and left so).
# savebench_damaged: the loaded save with one byte changed in its compressed data; savebench_old: its header saying
# ALIFE_VERSION 6.
set -u
TAG=${1:?tag}; EXE=${2:?exe}; PARTS=${3:?parts true/false}; SAVE=${4:-bench_esc}
G=${G:-/srv/cf/anomaly-game-live}
OUT=${OUT:-/srv/cf/anomaly-test-live/savebench}
SAVE_DIR=${SAVE_DIR:-/srv/cf/anomaly-test-live/loadbench/save}
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-load} WINEDEBUG=-all ALSOFT_DRIVERS=null DISPLAY=${BENCH_DISPLAY:-:93}
R=$OUT/runs/$TAG

cd "$G" || exit 1
mkdir -p bin_load appdata_load/savedgames "$R"
for f in bin/*; do n=$(basename "$f"); [ "$n" = AnomalyDX11.exe ] || ln -sfn "../$f" "bin_load/$n"; done
cp -f "$EXE" bin_load/AnomalyDX11.exe
sed 's/^\(\$app_data_root\$[^|]*|[^|]*|[^|]*|\).*/\1 appdata_load\\/' fsgame.ltx > fsgame_load.ltx
u=appdata_load/user.ltx
[ -f "$u" ] || cp appdata_seed/user.ltx "$u"
sed -i '/^\(snd_cache_size\|g_always_active\|keypress_on_start\|snd_volume_eff\|snd_volume_music\|log_timestamps\) /d' "$u"
printf 'snd_cache_size 8\ng_always_active on\nkeypress_on_start off\nsnd_volume_eff 0\nsnd_volume_music 0\nlog_timestamps 1\n' >> "$u"
sed -i "s/^parts\( *\)= *[a-z]*/parts\1= $PARTS/" gamedata/configs/mod_system_coop.ltx
grep -q "^parts *= *$PARTS" gamedata/configs/mod_system_coop.ltx || { echo "no [save_format] parts in the game's mod_system_coop.ltx"; exit 1; }
rm -rf appdata_load/logs appdata_load/savedgames/*
cp "$SAVE_DIR/$SAVE".* appdata_load/savedgames/
python3 - "$G/appdata_load/savedgames" "$SAVE" <<'PY'
import sys, os
d, name = sys.argv[1], sys.argv[2]
b = bytearray(open(os.path.join(d, name + '.scop'), 'rb').read())
dmg = bytearray(b); dmg[len(dmg) // 2] ^= 0x5a
open(os.path.join(d, 'savebench_damaged.scop'), 'wb').write(dmg)
old = bytearray(b)
if old[:4] == b'\xff\xff\xff\xff': old[4:8] = (6).to_bytes(4, 'little')
else: old[8:12] = (6).to_bytes(4, 'little')  # parts layout: ALIFE_VERSION is the third word
open(os.path.join(d, 'savebench_old.scop'), 'wb').write(old)
PY
: > appdata_load/coop_bot_status.txt
: > appdata_load/coop_bot_resume.txt
pgrep -f "Xvfb $DISPLAY" >/dev/null || { Xvfb "$DISPLAY" -screen 0 1024x768x24 >/dev/null 2>&1 & sleep 1; }
timeout 900 wine bin_load/AnomalyDX11.exe -fsltx fsgame_load.ltx -null_render -coop_bot savebench \
	-start "server($SAVE/single/alife/load)" "client(localhost)" > "$R/wine.log" 2>&1
echo "exit $?" >> "$R/wine.log"
WINEPREFIX=$WINEPREFIX wineserver -k 2>/dev/null
cp appdata_load/logs/*.log "$R/" 2>/dev/null
cp appdata_load/coop_bot_status.txt "$R/"
ls -l appdata_load/savedgames/ > "$R/savedgames.txt"
mkdir -p "$R/saves" && cp appdata_load/savedgames/savebench_[1-4].scop "$R/saves/" 2>/dev/null
L=$(ls "$R"/xray*.log | head -1)
echo "== $TAG (parts = $PARTS, loaded $SAVE)"
grep -a "successfully loaded\|successfully saved\|Cannot load\|Cannot find" "$L" | sed 's/^.*\] //'
grep -a "^\[load\]\|alife: read" "$L" | head -3
tail -1 "$R/wine.log"
