#!/bin/bash
# Build the hands harness with clang-cl + xwin (as tools/linux-build) and run it under Wine on HUD motions of the
# game, then check the result (verify.py).
#   tools/hands/harness/run.sh <game root> [omf filter...]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
GAME=${1:?game root}; shift
OUT="${OUT:-$ROOT/_build/hands_harness}"
XWIN="${XWIN:-/opt/xwin}"
LLVM="$(ls -d /usr/lib/llvm-*/bin | sort -V | tail -1)"
mkdir -p "$OUT"
"$LLVM/clang-cl" --target=x86_64-pc-windows-msvc -fms-compatibility-version=19.44 /nologo /std:c++17 /permissive /O2 \
	/EHsc /MD /imsvc"$XWIN/crt/include" /imsvc"$XWIN/sdk/include/ucrt" /imsvc"$XWIN/sdk/include/um" \
	/imsvc"$XWIN/sdk/include/shared" /clang:-fno-spell-checking -fms-compatibility -fms-extensions /w \
	/I"$HERE" /I"$ROOT/src" /FI"$HERE/shim.h" /c "$HERE/harness.cpp" /Fo"$OUT/harness.obj"
"$LLVM/lld-link" /nologo /subsystem:console /out:"$OUT/harness.exe" "$OUT/harness.obj" \
	/libpath:"$XWIN/crt/lib/x86_64" /libpath:"$XWIN/sdk/lib/um/x86_64" /libpath:"$XWIN/sdk/lib/ucrt/x86_64"
python3 "$HERE/export.py" "$GAME" "$ROOT/gamedata/configs/hud_hands.ltx" "$OUT/in.bin" "$@"
export WINEDEBUG=-all WINEPREFIX="${WINEPREFIX:-$HOME/.wine-harness}"
wine "$OUT/harness.exe" "$(winepath -w "$OUT/in.bin")" "$(winepath -w "$OUT/out.bin")"
python3 "$HERE/verify.py" "$GAME" "$ROOT/gamedata/configs/hud_hands.ltx" "$OUT/in.bin" "$OUT/out.bin"
