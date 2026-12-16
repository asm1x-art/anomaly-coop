#!/bin/bash
# Makes a stand for the level compilers under Wine on the server (see run_compiler.sh).
#   stand_setup.sh <stand dir> <game dir> <compiler src dir> <build bin dir>
#   e.g. stand_setup.sh /srv/cf/levels-work/stand /srv/cf/anomaly-game-live /srv/cf/levels-work/src /srv/cf/levels-work/src/_build/bin
# <stand>: fsgame.ltx from the game, db -> the game's archives (read only; the CoP xrCore reads Anomaly's .db
# directly, shaders_xrlc.xr / gamemtl.xr / textures\*.thm come from there), gamedata\levels_src\ for the editor's
# build.* files, bin_clang\ with the compilers and their DLLs. The Wine prefix is <stand>/../wpfx, its crash
# dialog and debugger off (a crash otherwise waits for a click or hangs in winedbg). Native DLLs Wine lacks, fetched once into <stand>/../redist:
#   concrt140.dll (VC++ 2015-2022 redist): Wine's builtin has no Concurrency::details::_Cancellation_beacon::
#     _Confirm_cancel, which nvtt.dll calls when DXT.dll compresses the lightmaps (abort, then a hang);
#   d3dx9_43.dll (DirectX June 2010 redist): Wine's builtin has no D3DXOptimizeVertices (xrLC, OGF export).
# Run the compilers with WINEDLLOVERRIDES="concrt140,d3dx9_43=n,b".
set -eu
stand=$1; game=$2; src=$3; bin=$4
work=$(dirname "$(realpath -m "$stand")")
mkdir -p "$stand/gamedata/levels" "$stand/gamedata/levels_src" "$stand/appdata/logs" "$stand/bin_clang"
cp "$game/fsgame.ltx" "$stand/fsgame.ltx"
ln -sfn "$game/db" "$stand/db"

export WINEPREFIX=$work/wpfx WINEDEBUG=-all
[ -d "$WINEPREFIX" ] || wineboot -i >/dev/null 2>&1
wine reg add 'HKCU\Software\Wine\WineDbg' /v ShowCrashDialog /t REG_DWORD /d 0 /f >/dev/null 2>&1
# no debugger on a crash: `winedbg --auto` hangs and keeps the compiler alive until the timeout
wine reg delete 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\AeDebug' /v Debugger /f >/dev/null 2>&1 || true
wineserver -w

redist=$work/redist
mkdir -p "$redist"
if [ ! -f "$redist/concrt140.dll" ]; then
    d=$(mktemp -d)
    curl -sL -o "$d/vc_redist.x64.exe" https://aka.ms/vs/17/release/vc_redist.x64.exe
    # the burn bundle's attached container is a plain cabinet after the exe; one of its entries is the x64 runtime cab
    python3 -I - "$d/vc_redist.x64.exe" "$d/payload.cab" <<'EOF'
import struct, sys
d = open(sys.argv[1], "rb").read()
cabs = []
i = d.find(b"MSCF\0\0\0\0")
while i >= 0:
    size = struct.unpack_from("<I", d, i + 8)[0]
    if 0 < size <= len(d) - i:
        cabs.append((size, i))
    i = d.find(b"MSCF\0\0\0\0", i + 4)
size, at = max(cabs)
open(sys.argv[2], "wb").write(d[at:at + size])
EOF
    7z x -y -o"$d/p" "$d/payload.cab" >/dev/null
    for f in "$d"/p/*; do 7z l "$f" 2>/dev/null | grep -q concrt140.dll_amd64 && 7z x -y -o"$d/rt" "$f" >/dev/null; done
    cp "$d/rt/concrt140.dll_amd64" "$redist/concrt140.dll"
    rm -rf "$d"
fi
if [ ! -f "$redist/d3dx9_43.dll" ]; then
    d=$(mktemp -d)
    curl -sL -o "$d/dx.exe" https://download.microsoft.com/download/8/4/A/84A35BF1-DAFE-4AE8-82AF-AD2AE20B6B14/directx_Jun2010_redist.exe
    7z x -y -o"$d" "$d/dx.exe" Jun2010_d3dx9_43_x64.cab >/dev/null
    7z x -y -o"$d" "$d/Jun2010_d3dx9_43_x64.cab" d3dx9_43.dll >/dev/null
    cp "$d/d3dx9_43.dll" "$redist/d3dx9_43.dll"
    rm -rf "$d"
fi

cp "$bin"/*.exe "$bin"/*.dll "$stand/bin_clang/"
for f in FreeImage.dll MagicFM.dll nvtt.dll BugTrap-x64.dll; do cp "$src/SDK/binaries/x64/$f" "$stand/bin_clang/"; done
cp "$redist/concrt140.dll" "$redist/d3dx9_43.dll" "$stand/bin_clang/"
echo "stand ready: $stand"
