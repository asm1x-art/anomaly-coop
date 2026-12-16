#!/bin/bash
# Build the path jobs harness with clang-cl + xwin (as tools/linux-build) and run it under Wine.
# Usage: tools/mt_paths_harness/run.sh [searches=3000] [repeats=3]
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${OUT:-$ROOT/_build/mt_paths_harness}"
XWIN="${XWIN:-/opt/xwin}"
LLVM="$(ls -d /usr/lib/llvm-*/bin | sort -V | tail -1)"
mkdir -p "$OUT"

"$LLVM/clang-cl" --target=x86_64-pc-windows-msvc -fms-compatibility-version=19.44 /nologo /std:c++17 /O2 /EHsc /MD \
	/imsvc"$XWIN/crt/include" /imsvc"$XWIN/sdk/include/ucrt" /imsvc"$XWIN/sdk/include/um" /imsvc"$XWIN/sdk/include/shared" \
	/clang:-fno-spell-checking -fms-compatibility -fms-extensions /w \
	/I"$HERE" /I"$ROOT/src/xrGame" /I"$ROOT/src/3rd party" \
	/FI"$HERE/shim.h" /c "$HERE/harness.cpp" /Fo"$OUT/harness.obj"
"$LLVM/lld-link" /nologo /subsystem:console /out:"$OUT/harness.exe" "$OUT/harness.obj" \
	/libpath:"$XWIN/crt/lib/x86_64" /libpath:"$XWIN/sdk/lib/um/x86_64" /libpath:"$XWIN/sdk/lib/ucrt/x86_64" \
	/libpath:"$ROOT/sdk/libraries/x64" tbb.lib
cp -f "$ROOT/sdk/binaries/tbb.dll" "$OUT/"

export WINEDEBUG=-all WINEPREFIX="${WINEPREFIX:-$HOME/.wine-harness}"
wine "$OUT/harness.exe" "$@"
