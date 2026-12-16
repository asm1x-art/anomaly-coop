#!/bin/bash
# Static analysis with clang-tidy over the Linux build's compile database, one project at a time.
#   python3 tools/linux-build/gen_ninja.py --no-pch --out _build/sa
#   ninja -C _build/sa -t compdb > _build/sa/compile_commands.json
#   tools/static-analysis/run.sh <project> [regex on source path]   (e.g. xrCore, xrRender_R4, xrGame '/xrGame/ui/')
#   python3 tools/static-analysis/agg.py <out dir> <project...>       (unique warnings; V=-v adds the path notes)
# Logs go to $SA_OUT (default _build/sa/tidy/<project>); finished files are skipped on a rerun. -P3 by default.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
P=$1; F=${2:-.}
OUT=${SA_OUT:-$ROOT/_build/sa/tidy}
JOBS=${SA_JOBS:-3}
TIDY=${CLANG_TIDY:-clang-tidy-22}
mkdir -p "$OUT/$P"
python3 - "$ROOT" "$P" "$F" > "$OUT/$P.files" <<'PY'
import json,sys,re
root,proj,rx=sys.argv[1:]
d=json.load(open(root+'/_build/sa/compile_commands.json'))
for x in d:
    if '/obj/%s/'%proj in x['output'] and re.search(rx, x['file']) and x['file'].endswith(('.cpp','.cxx','.cc')):
        print(x['file'])
PY
export ROOT P OUT TIDY
export C=$(tr -d '\n' < "$ROOT/tools/static-analysis/checks.txt")
xargs -a "$OUT/$P.files" -d '\n' -P"$JOBS" -I{} sh -c 'o="$OUT/$P/$(echo "{}" | md5sum | cut -c1-12).log"; [ -s "$o.done" ] && exit 0; nice "$TIDY" -p "$ROOT/_build/sa" --checks="$C" --header-filter="${SA_HF:-$ROOT/src/(xr|Layers).*}" --exclude-header-filter="${SA_XHF:-.*3rd party.*}" --quiet "{}" > "$o" 2>&1; echo "{}" > "$o.done"'
echo "done: $P ($(wc -l < "$OUT/$P.files") files)"
