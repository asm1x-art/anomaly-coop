# Linux build (clang-cl + lld-link) — state 2026-12-15 (WIP)

Goal: compile and link the engine (DX11|x64 = xrEngine ReleaseR4 + static libs → AnomalyDX11.exe) on the
dev server `stalker-dev-claude` (Ubuntu 24.04) for long engine work from Claude Code. No game runs here.

## Server setup (done)
- User `dev` (sudo NOPASSWD), tmux auto-attach session `claude` on interactive SSH, Claude Code in ~/.local/bin.
- LLVM 22 from apt.llvm.org: /usr/lib/llvm-22/bin (clang-cl, lld-link, llvm-lib, llvm-rc, llvm-mt).
- xwin 0.10.0: MSVC CRT 14.44 + Windows SDK 10.0.26100 (+ATL) splatted **without symlinks** into
  /srv/cf/xwin (/opt/xwin is a symlink to it). Cache: /opt/xwin-cache.
- Legacy DirectX SDK: taken from the repo (sdk/include/dxsdk, sdk/libraries/x64), nothing extra needed.
- **Case-insensitive FS**: /srv/casefold.img (ext4 -O casefold, 80G sparse) mounted at /srv/cf; the repo lives in
  /srv/cf/anomaly-coop (chattr +F) bind-mounted to /home/dev/anomaly-coop (fstab). Sources include headers with
  wrong case (PSAPI.h, StdAfx.h...), so the repo and xwin must stay on this volume.
- DLSS SDK: tools/linux-build/get_dlss_sdk.sh (already fetched into src/3rd party/nvngx_dlss, git-ignored).
- Submodule optick-git initialised.

## Build
    python3 tools/linux-build/gen_ninja.py            # writes _build/linux/build.ninja (DX11|x64)
    ninja -C _build/linux -j4 -k 0                    # default target: xrEngine (AnomalyDX11.exe)
    ninja -C _build/linux all                         # also R1/R2/R3 libs the .sln builds
    ninja -C _build/linux xrGame                      # one project
Targets in build.ninja are absolute paths (ninja $(pwd)/obj/<proj>/<file>.obj).
Options: --no-pch, --optimize none (/Od quick checks), --lto, --pdb, --warnings.
Error summary helper on the server: ~/errs <logfile>.

## Status
- Builds clean: LuaJIT-2 (via luajit_gen.sh, host buildvm), xrCore, xrXMLParser and most small libs.
- First full -k 0 pass (before the fixes below) showed these error classes:
  1. ExceptionHandling=false projects: clang refuses try/throw → now `/EHsc /U_CPPUNWIND` (fixed in generator).
  2. FactoryPtr.h specialisations without `template<>` → fixed in source.
  3. luabind overload_rep_base.hpp explicit instantiation inside namespace → moved out (fixed).
  4. PCH: files in subdirs whose `#include "stdafx.h"` does not resolve to the PCH header
     (xrPhysics/tri-colliderknoopc/*, xrPhysics/dcylinder/*, xrServerEntities/PHNetState.cpp compiled in xrPhysics).
     MSVC /Yu doesn't care; clang does. TODO in gen_ninja.py: for /Yu files, if "stdafx.h" doesn't resolve from the
     file's dir, append `/I<pch creator dir>`; if it resolves to a *different* stdafx.h, decide (drop PCH or /FI).
  5. xrPhysics/tri-colliderknoopc/dTriCylinder.cpp (and dTriList, dTriSphere) hang for minutes when compiled
     WITH the PCH, but compile in 1.5 s (both /O2 and /Od) WITHOUT it when `/I src/xrPhysics` is added.
     So the fix for 4 and 5: such files (stdafx.h not resolvable from their own dir) -> no PCH + `/I<pch creator dir>`.
- Not yet tried: xrGame (1258 files), render libs, the final lld-link of AnomalyDX11.exe, llvm-rc of resource.rc
  (shim/afxres.h provided), manifest embedding.

## Source fixes so far (MSVC behaviour unchanged)
- luajit-2/src/lj_def.h: clang uses <intrin.h> instead of the uint32_t* _BitScan* declarations.
- xrCore/xr_trims.cpp: `p > 0` on pointers → `p != 0` (two places that compile).
- xrCore/mezz_stringbuffer.{h,cpp}: getFilename takes const std::string&.
- xrCore/Xr_ini.cpp: MezzStringBuffer → xr_string by direct init.
- xrCore/crc32.cpp: crc32_sse42 gets __attribute__((target("sse4.2"))) under clang (CPUID-dispatched).
- Include/xrRender/FactoryPtr.h: `template <>` on the member specialisations.
- luabind/detail/overload_rep_base.hpp: std::function explicit instantiation at global scope.

## Next steps
1. Fix item 4 in gen_ninja.py, check item 5, run `ninja -k 0 all`, iterate on error classes (flags first,
   minimal source fixes second; every fix → a line in CLAUDE.md "Linux build" gotchas).
2. Link AnomalyDX11.exe; fix missing libs/symbols.
3. Measure: clean build `/usr/bin/time -v ninja -j4` (time + peak RSS), incremental after touching one
   xrGame .cpp and one widely used header.
4. Notion page «Сервер разработки stalker-dev-claude» (6 · Инфраструктура): fill measurements, open issues.
