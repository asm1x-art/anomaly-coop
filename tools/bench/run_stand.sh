#!/bin/bash
# The bench suite on the dev server's stand (Wine, Xvfb, -null_render): checks that the suite itself works end to end
# (routes, settings, combat, emission, results). Frame times here mean nothing (no video card); the PC runs
# tools/bench/run-bench.ps1 for the numbers.
#
#   tools/bench/run_stand.sh <exe> [suite] [extra game args]       (suite default: smoke)
#   env: G (game folder, default /srv/cf/anomaly-game-live), SAVE (default bench_esc), SAVE_DIR, OUT
#
# Own folders in the game: bin_bench/ (exe copied, rest linked to bin/), appdata_bench/, fsgame_bench.ltx; the suite's
# script and config are copied into the game's gamedata and removed again at the end (CLEAN=0 keeps everything).
set -u
EXE=$(readlink -f "${1:?exe}"); SUITE=${2:-smoke}; EXTRA=${3:-}
G=${G:-/srv/cf/anomaly-game-live}
SAVE=${SAVE:-bench_esc}
SAVE_DIR=${SAVE_DIR:-/srv/cf/anomaly-test-live/loadbench/save}
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
OUT=${OUT:-$REPO/_build/bench/stand-$(date +%m%d-%H%M)}
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-load} WINEDEBUG=-all ALSOFT_DRIVERS=null DISPLAY=${BENCH_DISPLAY:-:94}
FILES="scripts/bench_run.script configs/mod_system_bench.ltx"

cd "$G" || exit 1
for f in $FILES; do
	[ -e "gamedata/$f" ] && ! cmp -s "gamedata/$f" "$REPO/gamedata/$f" && { echo "gamedata/$f differs from the repo: not overwritten"; exit 1; }
done
mkdir -p bin_bench appdata_bench/savedgames "$OUT"
for f in bin/*; do n=$(basename "$f"); [ "$n" = AnomalyDX11.exe ] || ln -sfn "../$f" "bin_bench/$n"; done
cp -f "$EXE" bin_bench/AnomalyDX11.exe || exit 1
for f in $FILES; do cp "$REPO/gamedata/$f" "gamedata/$f"; done
sed 's/^\(\$app_data_root\$[^|]*|[^|]*|[^|]*|\).*/\1 appdata_bench\\/' fsgame.ltx > fsgame_bench.ltx
u=appdata_bench/user.ltx
[ -f "$u" ] || cp appdata_seed/user.ltx "$u"
sed -i '/^\(snd_cache_size\|g_always_active\|keypress_on_start\|snd_volume_eff\|snd_volume_music\|log_timestamps\) /d' "$u"
printf 'snd_cache_size 8\ng_always_active on\nkeypress_on_start off\nsnd_volume_eff 0\nsnd_volume_music 0\nlog_timestamps 1\n' >> "$u"
rm -rf appdata_bench/logs appdata_bench/savedgames/* appdata_bench/bench_results.jsonl appdata_bench/bench_status.txt \
	appdata_bench/bench_resume.txt
cp "$SAVE_DIR/$SAVE".* appdata_bench/savedgames/

pgrep -f "Xvfb $DISPLAY" >/dev/null || { Xvfb "$DISPLAY" -screen 0 1024x768x24 >/dev/null 2>&1 & sleep 1; }
printf '{"tag": "%s", "date": "%s", "suite": "%s", "exe": "%s", "exe_sha256": "%s", "branch": "%s", "game": "%s", "null_render": true}\n' \
	"$(basename "$OUT")" "$(date '+%Y-%m-%d %H:%M')" "$SUITE" "$EXE" "$(sha256sum "$EXE" | cut -d' ' -f1)" \
	"$(git -C "$REPO" rev-parse --abbrev-ref HEAD) $(git -C "$REPO" rev-parse --short HEAD)" "$G" > "$OUT/meta.json"
date +%H:%M:%S.%3N > "$OUT/t0.txt"
timeout ${TIMEOUT:-3600} wine bin_bench/AnomalyDX11.exe -fsltx fsgame_bench.ltx -null_render -nosplashwindow \
	-bench "$SUITE" $EXTRA -start "server($SAVE/single/alife/load)" "client(localhost)" > "$OUT/wine.log" 2>&1
echo "exit $?" >> "$OUT/wine.log"
WINEPREFIX=$WINEPREFIX wineserver -k 2>/dev/null
cp appdata_bench/logs/*.log "$OUT/xray.log" 2>/dev/null
cp appdata_bench/bench_results.jsonl appdata_bench/bench_status.txt "$OUT/" 2>/dev/null
if [ "${CLEAN:-1}" = 1 ]; then
	for f in $FILES; do rm -f "gamedata/$f"; done
	rm -rf bin_bench appdata_bench fsgame_bench.ltx
fi
echo "results: $OUT"
python3 "$HERE/report.py" "$OUT"
