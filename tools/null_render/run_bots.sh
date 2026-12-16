#!/bin/bash
# Bots on a Linux server (task "Null render and headless clients"): N games without a video card (-null_render)
# under Wine, each playing a scenario of coop_bot.script (-coop_bot <scenario>) against a co-op server, watched for
# crashes and memory growth.
#
#   tools/null_render/run_bots.sh <game dir> <server host:port> [count=2] [scenario=walk] [minutes=30]
#
# <game dir> is an Anomaly install with the co-op exe in bin\ (and fsgame.ltx next to it). Each bot gets its own exe
# folder bin_bot<N> (the game allows one copy per exe folder) and appdata_bot<N> (fsgame_bot<N>.ltx); the folders
# stay for the next run. All bots share one Xvfb (DirectInput needs a window even when it is never shown) and one
# Wine prefix ($WINEPREFIX, default ~/.wine-bots). Sound goes to OpenAL's null device (ALSOFT_DRIVERS=null): the
# sound system stays up without a sound card. Every minute: per bot alive or not, resident memory, its last status
# line; at the end the memory growth from the first sample to the last. Ctrl+C stops the bots.
set -u
GAME=${1:?game dir}; SERVER=${2:?server host:port}; COUNT=${3:-2}; SCENARIO=${4:-walk}; MINUTES=${5:-30}
export WINEPREFIX=${WINEPREFIX:-$HOME/.wine-bots} WINEDEBUG=${WINEDEBUG:--all} ALSOFT_DRIVERS=null
DISPLAY_NUM=${BOTS_DISPLAY:-:97}

cd "$GAME" || exit 1
[ -f bin/AnomalyDX11.exe ] && [ -f fsgame.ltx ] || { echo "no bin/AnomalyDX11.exe or fsgame.ltx in $GAME"; exit 1; }

Xvfb "$DISPLAY_NUM" -screen 0 1024x768x24 >/dev/null 2>&1 &
XVFB=$!
export DISPLAY=$DISPLAY_NUM
sleep 1

declare -a PIDS FIRST_KB
for i in $(seq 1 "$COUNT"); do
	b=bin_bot$i
	mkdir -p "$b"
	for f in bin/*; do # the exe copied (the single-copy lock goes by its folder), the rest linked
		n=$(basename "$f")
		if [ "$n" = AnomalyDX11.exe ]; then cp -f "$f" "$b/$n"; else ln -sfn "../$f" "$b/$n"; fi
	done
	sed 's/^\(\$app_data_root\$[^|]*|[^|]*|[^|]*|\).*/\1 appdata_bot'"$i"'\\/' fsgame.ltx > "fsgame_bot$i.ltx"
	mkdir -p "appdata_bot$i"
	# the player's settings, plus what a bot needs: no key to start, always active, a small sound cache (the
	# default 512 MB is half of a bot's memory), sound on but at zero volume (never -nosound: it stalls the script
	# time events ~10 s after load)
	u="appdata_bot$i/user.ltx"
	[ -f "$u" ] || { [ -f appdata/user.ltx ] && cp appdata/user.ltx "$u" || : > "$u"; }
	sed -i '/^\(snd_cache_size\|g_always_active\|keypress_on_start\|snd_volume_eff\|snd_volume_music\) /d' "$u"
	printf 'snd_cache_size 8\ng_always_active on\nkeypress_on_start off\nsnd_volume_eff 0\nsnd_volume_music 0\n' >> "$u"
	: > "appdata_bot$i/coop_bot_status.txt"
	# -coop_connect last: it takes the words after it (address, name)
	wine "$b/AnomalyDX11.exe" -fsltx "fsgame_bot$i.ltx" -null_render -coop_bot "$SCENARIO" -coop_auto \
		-coop_pick_save newest -coop_connect "$SERVER" "bot$i" >"appdata_bot$i/wine.log" 2>&1 &
	PIDS[$i]=$!
	echo "bot$i: started (wine pid ${PIDS[$i]})"
	sleep 5
done

trap 'echo stopping; for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null; done; wineserver -k; kill $XVFB; exit' INT TERM

rss_kb() { # the game process itself (not the wine launcher): its exe folder is in the command line
	ps -eo rss=,args= | grep -i "bin_bot$1[\\/]AnomalyDX11.exe" | grep -v grep | awk '{s+=$1} END {print s+0}'
}

for m in $(seq 1 "$MINUTES"); do
	sleep 60
	echo "--- minute $m"
	for i in $(seq 1 "$COUNT"); do
		kb=$(rss_kb "$i")
		[ -z "${FIRST_KB[$i]:-}" ] && [ "$kb" -gt 0 ] && FIRST_KB[$i]=$kb
		alive=dead; kill -0 "${PIDS[$i]}" 2>/dev/null && alive=alive
		last=$(tail -1 "appdata_bot$i/coop_bot_status.txt" 2>/dev/null)
		echo "bot$i $alive rss=$((kb / 1024))MB | $last"
	done
done

echo "--- memory growth (first sample -> last)"
for i in $(seq 1 "$COUNT"); do
	kb=$(rss_kb "$i")
	echo "bot$i: $(( ${FIRST_KB[$i]:-0} / 1024 )) MB -> $((kb / 1024)) MB"
	grep -hE "^FATAL ERROR|^at address" "appdata_bot$i/logs/"*.log 2>/dev/null | sed "s/^/bot$i: /"
done
for p in "${PIDS[@]}"; do kill "$p" 2>/dev/null; done
wineserver -k
kill $XVFB
