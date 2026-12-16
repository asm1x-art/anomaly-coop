#!/bin/bash
# After upload-to-dev.ps1 (PC -> dev server): checks the upload, lays the game out and starts the test stand
# (docs/coop/multiplayer.md "Null-рендер и боты"): Xvfb, coop-server with the headless host (under Wine), 2 bots.
#
#   tools/server-upload/finish-on-server.sh [--dry-run] [--no-start] [--stop] [--bots N] [--minutes M]
#
#   --dry-run   only check and say what would be done (changes nothing, starts nothing)
#   --no-start  check and lay out, start nothing
#   --stop      stop the running stand (server, host, bots, Xvfb) and copy the games' logs into its run folder
#   --bots N    bots (default 2), --minutes M: how long run_bots.sh runs them (default 60)
#
# Folders (environment): GAME=/srv/cf/anomaly-game (upload target), TEST=/srv/cf/anomaly-test (server config
# $TEST/server_host.cfg, world $TEST/data), the repo = this script's ../.. . Logs: $TEST/run-<date>/ (server.log,
# bots.log, game logs after --stop); $TEST/current-run points at the last one.
#
# Layout: db/ as uploaded; gamedata = gamedata-pc (the PC's files that are not in the repo) with the repo's gamedata
# over it (repo files win); fsgame.ltx = the PC's (.upload/fsgame.ltx). Files in db/ and gamedata-pc/ that are not
# in the upload's manifest (a pack deleted on the PC) go to .upload/removed-<date>/. The host's user.ltx gets zero
# volume and a small sound cache: sound on OpenAL's null device, never -nosound (it stalls the script time events).
set -u
GAME=${GAME:-/srv/cf/anomaly-game}
TEST=${TEST:-/srv/cf/anomaly-test}
REPO=$(cd "$(dirname "$0")/../.." && pwd)
CFG=${CFG:-$TEST/server_host.cfg}
HOST_DISPLAY=${HOST_DISPLAY:-:98}
HOST_PREFIX=${HOST_PREFIX:-$HOME/.wine-host}
DRY=0; START=1; STOP=0; BOTS=2; MINUTES=60; BOTS_DELAY=${BOTS_DELAY:-60}
while [ $# -gt 0 ]; do
	case $1 in
		--dry-run) DRY=1; START=0 ;;
		--no-start) START=0 ;;
		--stop) STOP=1 ;;
		--bots) BOTS=$2; shift ;;
		--minutes) MINUTES=$2; shift ;;
		*) echo "unknown option $1"; exit 2 ;;
	esac
	shift
done
STAMP=$(date +%Y%m%d-%H%M%S)
say() { echo "== $*"; }
fail() { echo "ERROR: $*" >&2; exit 1; }
act() { # a change: printed, and done unless --dry-run
	echo "   $*"
	[ $DRY = 1 ] || "$@" || fail "failed: $*"
}

# ---------- --stop
if [ $STOP = 1 ]; then
	RUN=$(readlink -f "$TEST/current-run") || fail "no $TEST/current-run"
	say "stopping the stand of $RUN"
	while read -r name pid; do # each part started with setsid: its pid is its process group
		kill -TERM -- "-$pid" 2>/dev/null && echo "   $name ($pid) stopped"
	done < "$RUN/pids"
	sleep 3
	WINEPREFIX=$HOST_PREFIX wineserver -k 2>/dev/null
	WINEPREFIX=${BOTS_PREFIX:-$HOME/.wine-bots} wineserver -k 2>/dev/null
	while read -r name pid; do kill -KILL -- "-$pid" 2>/dev/null; done < "$RUN/pids"
	# the games' logs written during the run
	for d in "$GAME"/appdata*/; do
		[ -d "$d/logs" ] || continue
		mkdir -p "$RUN/logs/$(basename "$d")"
		find "$d/logs" -maxdepth 1 -type f -newer "$RUN/pids" -exec cp -p {} "$RUN/logs/$(basename "$d")/" \;
		[ -f "$d/coop_bot_status.txt" ] && cp -p "$d/coop_bot_status.txt" "$RUN/logs/$(basename "$d")/"
	done
	say "logs in $RUN"
	exit 0
fi

# ---------- 1. the upload is whole
UP=$GAME/.upload
[ -f "$UP/manifest.sha256" ] || fail "no $UP/manifest.sha256: the upload has not finished (run upload-to-dev.ps1 on the PC again)"
say "checking $(wc -l < "$UP/manifest.sha256") files against the manifest (sha256, takes a few minutes for ~20 GB)"
bad=$(cd "$GAME" && sha256sum -c --quiet "$UP/manifest.sha256" 2>&1)
[ -z "$bad" ] || { echo "$bad" | head -20; fail "the upload does not match its manifest: run upload-to-dev.ps1 on the PC again"; }
echo "   all match"

# ---------- 2. files left from an older upload
say "files in db/ and gamedata-pc/ that the PC no longer has"
stale=$(cd "$GAME" && LC_ALL=C comm -23 <(find db gamedata-pc -type f 2>/dev/null | LC_ALL=C sort) \
	<(sed 's/^[0-9a-f]*  //' "$UP/manifest.sha256" | LC_ALL=C sort))
if [ -n "$stale" ]; then
	while IFS= read -r f; do
		act mkdir -p "$UP/removed-$STAMP/$(dirname "$f")"
		act mv "$GAME/$f" "$UP/removed-$STAMP/$f"
	done <<< "$stale"
else echo "   none"; fi

# ---------- 3. gamedata: the PC's files, the repo's over them
say "gamedata = gamedata-pc + $REPO/gamedata (repo files win)"
[ -d "$GAME/gamedata-pc" ] || fail "no $GAME/gamedata-pc"
act rm -rf "$GAME/gamedata.new" "$GAME/gamedata.old"
act mkdir "$GAME/gamedata.new"
# case-insensitive like the PC (/srv/cf is a casefold volume; the flag only takes on an empty folder): otherwise
# the PC's Configs/ and the repo's configs/ would be two folders
if [ $DRY = 0 ] && ! chattr +F "$GAME/gamedata.new" 2>/dev/null && ! sudo -n chattr +F "$GAME/gamedata.new" 2>/dev/null; then
	echo "   (no casefold for gamedata: folders that differ only in case stay apart)"
fi
act cp -al "$GAME/gamedata-pc/." "$GAME/gamedata.new/" # hard links: no second copy of the PC's files
act cp -a --remove-destination "$REPO/gamedata/." "$GAME/gamedata.new/" # never writes through a hard link
[ -d "$GAME/gamedata" ] && act mv "$GAME/gamedata" "$GAME/gamedata.old"
act mv "$GAME/gamedata.new" "$GAME/gamedata"
act rm -rf "$GAME/gamedata.old"

# ---------- 4. the PC's fsgame.ltx
say "fsgame.ltx from the PC"
[ -f "$UP/fsgame.ltx" ] || fail "no $UP/fsgame.ltx"
if grep -nE '\|[A-Za-z]:[\\/]' "$UP/fsgame.ltx"; then fail "fsgame.ltx from the PC has absolute paths (above): the server has no such drive"; fi
[ -f "$GAME/fsgame.ltx.standin" ] || { [ -f "$GAME/fsgame.ltx" ] && act cp -p "$GAME/fsgame.ltx" "$GAME/fsgame.ltx.standin"; }
act cp "$UP/fsgame.ltx" "$GAME/fsgame.ltx"
# the host's appdata: $app_data_root$=...|...|$fs_root$|appdata\
appdata=$(tr -d '\r' < "$UP/fsgame.ltx" | sed -n 's/^\$app_data_root\$=[^|]*|[^|]*|\$fs_root\$|\(.*\)$/\1/p' | tr '\\' '/' | sed 's:/*$::')
appdata=${appdata:-appdata}
echo "   host appdata: $GAME/$appdata"

# ---------- 5. the host's user.ltx
say "host user.ltx: always active, no key to start, sound at zero volume, small sound cache"
u="$GAME/$appdata/user.ltx"
act mkdir -p "$GAME/$appdata"
if [ $DRY = 0 ]; then
	[ -f "$u" ] || : > "$u"
	sed -i '/^\(g_always_active\|keypress_on_start\|snd_cache_size\|snd_volume_eff\|snd_volume_music\) /d' "$u"
	printf 'g_always_active on\nkeypress_on_start off\nsnd_cache_size 8\nsnd_volume_eff 0\nsnd_volume_music 0\n' >> "$u"
fi
for f in db bin/AnomalyDX11.exe; do [ -e "$GAME/$f" ] || fail "no $GAME/$f"; done

[ $START = 1 ] || { say "$([ $DRY = 1 ] && echo 'dry run: nothing changed' || echo 'laid out, not started (--no-start)')"; exit 0; }

# ---------- 6. the stand
[ -f "$CFG" ] || fail "no server config $CFG"
port=$(sed -n 's/^port *= *\([0-9]*\).*/\1/p' "$CFG" | head -1); port=${port:-7777}
if ss -ltn "sport = :$port" | grep -q LISTEN; then fail "port $port is taken: a stand is running? ($0 --stop)"; fi
RUN=$TEST/run-$STAMP
mkdir -p "$RUN" || fail "no $RUN"
ln -sfn "$RUN" "$TEST/current-run"
: > "$RUN/pids"
say "stand: logs in $RUN"
[ -d "$TEST/data" ] && tar -czf "$RUN/data-before.tgz" -C "$TEST" data && echo "   world backed up: $RUN/data-before.tgz"

export WINEDEBUG=${WINEDEBUG:--all}
setsid Xvfb "$HOST_DISPLAY" -screen 0 1024x768x24 > "$RUN/xvfb.log" 2>&1 < /dev/null &
echo "xvfb $!" >> "$RUN/pids"
sleep 1
if [ ! -d "$HOST_PREFIX" ]; then
	echo "   new Wine prefix $HOST_PREFIX (once, ~1 min)"
	DISPLAY=$HOST_DISPLAY WINEPREFIX=$HOST_PREFIX wineboot -i > "$RUN/wineboot.log" 2>&1
fi
# the server starts the host itself (host.js: wine, ALSOFT_DRIVERS=null) and restarts it when it falls
(cd "$TEST" && DISPLAY=$HOST_DISPLAY WINEPREFIX=$HOST_PREFIX exec setsid node "$REPO/coop-server/index.js" "$CFG" \
	> "$RUN/server.log" 2>&1 < /dev/null) &
echo "server $!" >> "$RUN/pids"
for _ in $(seq 1 30); do grep -q 'listening' "$RUN/server.log" && break; sleep 1; done
grep -q 'listening' "$RUN/server.log" || { tail "$RUN/server.log"; fail "the server did not start"; }
echo "   server on port $port, host starting"
# bots once the host has had time to load
setsid bash -c 'sleep "$1"; shift; exec "$@"' bots "$BOTS_DELAY" "$REPO/tools/null_render/run_bots.sh" "$GAME" \
	"127.0.0.1:$port" "$BOTS" walk "$MINUTES" > "$RUN/bots.log" 2>&1 < /dev/null &
echo "bots $!" >> "$RUN/pids"
say "started: $BOTS bots in ${BOTS_DELAY} s for $MINUTES min"
echo "   tail -f $RUN/server.log $RUN/bots.log"
echo "   host log: $GAME/$appdata/logs/, bots: $GAME/appdata_bot*/logs/"
echo "   stop: $0 --stop"
