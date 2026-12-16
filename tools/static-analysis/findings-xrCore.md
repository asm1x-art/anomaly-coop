# Static analysis: xrCore (2026-12-16)

clang-tidy 22 over the DX11|x64 compile database (`tools/static-analysis/run.sh xrCore`, checks in `checks.txt`),
67 files. Failed asserts are `analyzer_noreturn` for the analyzer (`xrDebug.h`), so paths that continue after a failed
R_ASSERT are not reported. Shared xrCore headers reached from other modules are listed here too.

Filtered as noise (not listed): bugprone-throwing-static-initialization (12: globals with allocating constructors,
by design), bugprone-unchecked-string-to-number-conversion (15: `atoi`/`sscanf` in CInifile readers, by design),
bugprone-inc-dec-in-conditions (4: LZO library code).

| Where | Check | Verdict | Notes |
|---|---|---|---|
| xrCore/Xr_ini.cpp:1628 → _std_extensions.h:207 | unix.cstring.NullArg | **bug, fixed** | `r_string(S, nullptr)` logged an error and went on into `strcmp(…, NULL)` (access violation without a message). Now a fatal error that names the null argument. |
| xrCore/xrstring.cpp:230 (and :99) | unix.Stream | **bug, fixed** | Console `dbg_str_dump` writes to `d:\$str_dump$.txt`; with no D: drive `fopen` returns NULL and `fprintf` crashes. Now skipped when the file cannot be opened. |
| xrCore/xrsharedmem.cpp:79 | unix.Stream | **bug, fixed** | Same in `smem_container::dump` (`x:\$smem_dump$.txt`); no caller in the engine now, fixed together. |
| xrCore/_bitwise.h:89, :110 (iFloor/iCeil) | core.BitwiseShift | UB by design, not fixed | Float-to-int bit trick: for huge or tiny values the shift count goes out of 0..31. x86 `shl/shr` mask the count, both compilers emit plain shifts here. Candidate for replacing by `(int)floorf` later (perf check needed). |
| xrCore/_quaternion.h:368 | UndefinedBinaryOperatorResult | false positive | Reached via `Fquaternion::set(Fmatrix)`, which writes all four fields on every branch; the analyzer loses track. |
| xrCore/_vector3d.h:524 | UndefinedBinaryOperatorResult | false positive | From xrCDB ray query `isect_fpu`: coord components are written on every path that returns true (see findings-xrCDB.md). |
| xrCore/Model.cpp:389, :550, :564 | NullDereference / UndefinedBinaryOperatorResult | false positive | PPMd compressor (Shkarin): `Suffix` is non-null for order > 0, `Stats` holds `NumStats+1` entries; invariants the analyzer cannot see. Third-party algorithm, untouched. |
| xrCore/rt_lzo1x_9x.cpp:798 | StackAddressEscape | false positive | LZO keeps a pointer to the local compressor state in the caller's work memory; it is never read after return. |
| xrCore/rt_lzo_init.cpp:67 | sizeof-expression | false positive | LZO compile-time self-check macro. |
| xrCore/_math.cpp:255 | integer-division | intended | Clock rate in whole MHz for the log line. |
