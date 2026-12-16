#!/bin/bash
# Loading speed bench (task 12): one game without a video card (-null_render, Wine, Xvfb) loads a save offline and
# plays [coop_bot_loadbench] (two level changes, then quit). Writes runs/<tag>/xray.log (log_timestamps on) and
# prints the stages with tools/loading/report.py.
#
#   tools/loading/bench.sh <tag> <exe> [cold] [extra game args]
#   env: SAVE (default bench_esc), USER_LTX (console lines for this run), PERF=1 (perf samples, perf_stages.py)
#
# <exe>: the AnomalyDX11.exe to test. cold: drop the Linux page cache first (sudo), as after a reboot.
# Game folder $G (default /srv/cf/anomaly-game-live): bin_load/ (exe copied, rest linked to bin/), appdata_load/,
# fsgame_load.ltx; the save comes from $SAVE_DIR each run (the level changes autosave over it).
set -u
TAG=${1:?tag}; EXE=${2:?exe}; COLD=${3:-}; EXTRA=${4:-}
G=${G:-/srv/cf/anomaly-game-live}
OUT=${OUT:-/srv/cf/anomaly-test-live/loadbench}
SAVE_DIR=${SAVE_DIR:-$OUT/save}           # <name>.scop/.scoc to load
SAVE=${SAVE:-bench_esc}               # a save on Cordon
HERE=$(cd "$(dirname "$0")" && pwd)
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-load} WINEDEBUG=-all ALSOFT_DRIVERS=null DISPLAY=${BENCH_DISPLAY:-:93}

cd "$G" || exit 1
mkdir -p bin_load appdata_load/savedgames "$OUT/runs/$TAG"
for f in bin/*; do n=$(basename "$f"); [ "$n" = AnomalyDX11.exe ] || ln -sfn "../$f" "bin_load/$n"; done
cp -f "$EXE" bin_load/AnomalyDX11.exe
sed 's/^\(\$app_data_root\$[^|]*|[^|]*|[^|]*|\).*/\1 appdata_load\\/' fsgame.ltx > fsgame_load.ltx
u=appdata_load/user.ltx
[ -f "$u" ] || cp appdata_seed/user.ltx "$u"
sed -i '/^\(snd_cache_size\|g_always_active\|keypress_on_start\|snd_volume_eff\|snd_volume_music\|log_timestamps\|load_mem_stats\) /d' "$u"
printf 'snd_cache_size 8\ng_always_active on\nkeypress_on_start off\nsnd_volume_eff 0\nsnd_volume_music 0\nlog_timestamps 1\n' >> "$u"
# USER_LTX: extra console lines for this run (e.g. USER_LTX='load_mem_stats 1'); removed again by the next run
sed -i '/^# bench extra$/,$d' "$u"
[ -n "${USER_LTX:-}" ] && printf '# bench extra\n%s\n' "$USER_LTX" >> "$u"
rm -rf appdata_load/logs appdata_load/savedgames/*
cp "$SAVE_DIR"/* appdata_load/savedgames/
: > appdata_load/coop_bot_status.txt
: > appdata_load/coop_bot_resume.txt

pgrep -f "Xvfb $DISPLAY" >/dev/null || { Xvfb "$DISPLAY" -screen 0 1024x768x24 >/dev/null 2>&1 & sleep 1; }
[ "$COLD" = cold ] && { sync; echo 3 | sudo tee /proc/sys/vm/drop_caches >/dev/null; }

# PERF=1: samples of the whole machine (perf, wall-clock time stamps) into perf.data for tools/loading/perf_stages.py
# PERF_G=1: with call graphs (frame pointers; the kernel side is reliable, the game side is not)
# PERF=2: also every system call (raw_syscalls, needs the monotonic clock: clock_offset.txt = monotonic - wall)
if [ -n "${PERF:-}" ]; then
	CLK=realtime EV=
	[ "$PERF" = 2 ] && { CLK=monotonic EV="-e raw_syscalls:sys_enter"; python3 -c 'import time; print(time.clock_gettime(time.CLOCK_MONOTONIC) - time.time())' > "$OUT/runs/$TAG/clock_offset.txt"; }
	sudo perf record ${PERF_G:+-g} -e cpu-clock $EV -F 250 -a -k $CLK -o "$OUT/runs/$TAG/perf.data" >/dev/null 2>&1 &
	PERF_PID=$!
	sleep 1
fi
date -u +%H:%M:%S.%3N > "$OUT/runs/$TAG/t0.txt"
# -start last: it takes the words after it
timeout 900 wine bin_load/AnomalyDX11.exe -fsltx fsgame_load.ltx -null_render -coop_bot loadbench $EXTRA \
	-start "server($SAVE/single/alife/load)" "client(localhost)" > "$OUT/runs/$TAG/wine.log" 2>&1
echo "exit $?" >> "$OUT/runs/$TAG/wine.log"
if [ -n "${PERF:-}" ]; then
	sudo kill -INT "$PERF_PID"; sleep 3; sudo chown "$(id -u)" "$OUT/runs/$TAG/perf.data"
fi
date -u +%H:%M:%S.%3N > "$OUT/runs/$TAG/t_end.txt"
WINEPREFIX=$WINEPREFIX wineserver -k 2>/dev/null
cp appdata_load/logs/*.log "$OUT/runs/$TAG/xray.log" 2>/dev/null
cp appdata_load/coop_bot_status.txt "$OUT/runs/$TAG/"
python3 "$HERE/report.py" "$OUT/runs/$TAG" | tee "$OUT/runs/$TAG/report.txt"
