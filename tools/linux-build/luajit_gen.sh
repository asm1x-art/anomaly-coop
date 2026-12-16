#!/usr/bin/env bash
# Linux twin of src/3rd party/luajit-2/src/gen_luajit_artifacts.bat (x64): builds minilua and
# buildvm with the host compiler for a Windows x64 target and generates lj_vm.obj + headers.
# Usage: luajit_gen.sh <luajit src dir> <output dir>
set -euo pipefail
SRC="$1"; OUT="$2"
mkdir -p "$OUT/host" "$OUT/jit"
cc -O2 -w -o "$OUT/host/minilua" "$SRC/host/minilua.c" -lm
"$OUT/host/minilua" "$SRC/../dynasm/dynasm.lua" -LN -D WIN -D JIT -D FFI -D P64 \
    -o "$OUT/host/buildvm_arch.h" "$SRC/vm_x86.dasc"
cc -O2 -w -DLUAJIT_OS=LUAJIT_OS_WINDOWS -DLUAJIT_TARGET=LUAJIT_ARCH_x64 \
    -I"$OUT/host" -I"$SRC" -I"$SRC/../dynasm" -o "$OUT/host/buildvm" \
    "$SRC/host/buildvm.c" "$SRC/host/buildvm_peobj.c" "$SRC/host/buildvm_lib.c" \
    "$SRC/host/buildvm_asm.c" "$SRC/host/buildvm_fold.c"
LIBS="lib_base.c lib_math.c lib_bit.c lib_string.c lib_table.c lib_io.c lib_os.c lib_package.c lib_debug.c lib_jit.c lib_ffi.c"
cd "$SRC"
BV="$OUT/host/buildvm"
"$BV" -m peobj -o "$OUT/lj_vm.obj"
"$BV" -m bcdef -o "$OUT/lj_bcdef.h" $LIBS
"$BV" -m ffdef -o "$OUT/lj_ffdef.h" $LIBS
"$BV" -m libdef -o "$OUT/lj_libdef.h" $LIBS
"$BV" -m recdef -o "$OUT/lj_recdef.h" $LIBS
"$BV" -m vmdef -o "$OUT/jit/vmdef.lua" $LIBS
"$BV" -m folddef -o "$OUT/lj_folddef.h" lj_opt_fold.c
