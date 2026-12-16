#!/bin/sh
# Task 7 server tests: native Lua helpers vs their Lua originals under LuaJIT (apt: luajit libluajit-5.1-dev).
set -e
root=$(cd "$(dirname "$0")/../.." && pwd)
out=${TMPDIR:-/tmp}/lua_to_cpp_harness
g++ -O2 -std=c++17 -I/usr/include/luajit-2.1 -o "$out" "$root/tools/lua-to-cpp/harness.cpp" -lluajit-5.1
for t in "$root"/tools/lua-to-cpp/test_*.lua; do
	echo "== $(basename "$t")"
	"$out" "$t" "$root/gamedata/scripts"
done
