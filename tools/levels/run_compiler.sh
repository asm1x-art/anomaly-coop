#!/bin/bash
# Runs an X-Ray level compiler (xrLC / xrDO_Light / xrAI) under Wine + Xvfb on the server and times it.
#   run_compiler.sh <stand dir> <bin dir> <out dir> <exe> <args...>
#   e.g. run_compiler.sh /srv/cf/levels-work/stand bin_clang runs/lc1 xrLC.exe -f lc_test -silent
# The stand (made by stand_setup.sh) holds fsgame.ltx, gamedata\levels\<level>\build.prj and db -> the game's
# archives; <bin dir> is relative to the stand. The compiler writes into gamedata\levels\<level>\; this script
# copies its log (appdata\logs), /usr/bin/time -v and the level folder into <out dir> (relative to the stand
# unless absolute). Env: LEVELS_DISPLAY (default :91), LEVELS_WINEPREFIX (default <stand>/../wpfx),
# LEVELS_TIMEOUT seconds (default 14400), LEVELS_RESET=1: first copy gamedata\levels_src\<level>\ (the editor's
# build.* files) over a fresh gamedata\levels\<level>\. Peak memory is sampled from the Windows process every
# second (time -v only sees the wine launcher), CPU seconds too. Wine's crash dialog must be off (stand_setup.sh does it), or a crash
# waits for a click until the timeout.
set -u
stand=$(realpath "$1"); bin=$2; out=$3; exe=$4; shift 4
case "$out" in /*) ;; *) out="$stand/$out" ;; esac
export DISPLAY=${LEVELS_DISPLAY:-:91}
export WINEPREFIX=${LEVELS_WINEPREFIX:-$(dirname "$stand")/wpfx}
export WINEDEBUG=-all
export WINEDLLOVERRIDES=${WINEDLLOVERRIDES:-concrt140,d3dx9_43=n,b}  # native DLLs from stand_setup.sh
level=""
for a in "$@"; do case "$a" in -f*) level=${a#-f} ;; esac; done
for ((i = 1; i <= $#; i++)); do [ "${!i}" = "-f" ] && { j=$((i + 1)); level=${!j}; }; done
if ! xdpyinfo -display "$DISPLAY" >/dev/null 2>&1; then
    Xvfb "$DISPLAY" -screen 0 1024x768x24 >/dev/null 2>&1 &
    sleep 1
fi
mkdir -p "$out"
if [ "${LEVELS_RESET:-0}" = 1 ] && [ -n "$level" ]; then
    rm -rf "$stand/gamedata/levels/$level"
    cp -r "$stand/gamedata/levels_src/$level" "$stand/gamedata/levels/$level" || exit 1
fi
logs="$stand/appdata/logs"
mkdir -p "$logs"
marker=$(mktemp)
cd "$stand" || exit 1
start=$(date +%s.%N)
( peak=0; while sleep 1; do
    r=$(ps -C "$exe" -o rss=,times= 2>/dev/null | sort -n | tail -1)
    [ -z "$r" ] && continue
    set -- $r; [ "$1" -gt "$peak" ] && peak=$1 && echo "$peak" >"$out/peak_rss_kb"; echo "$2" >"$out/cpu_s"
done ) &
sampler=$!
/usr/bin/time -v -o "$out/time.txt" timeout "${LEVELS_TIMEOUT:-14400}" wine "$bin/$exe" "$@" >"$out/wine.out" 2>&1
rc=$?
end=$(date +%s.%N)
kill $sampler 2>/dev/null
wineserver -w 2>/dev/null
find "$logs" -maxdepth 1 -type f -newer "$marker" -exec cp {} "$out/" \;  # this run's log and crash dumps
rm -f "$marker"
[ -n "$level" ] && [ -d "gamedata/levels/$level" ] && cp -r "gamedata/levels/$level" "$out/level"
printf 'rc=%s wall=%.1fs\n' "$rc" "$(echo "$end - $start" | bc)" | tee "$out/result.txt"
echo "peak RSS $(( $(cat "$out/peak_rss_kb" 2>/dev/null || echo 0) / 1024 )) MB, CPU $(cat "$out/cpu_s" 2>/dev/null || echo 0) s (sampled each second)" | tee -a "$out/result.txt"
exit $rc
