# Linux build (clang-cl + lld-link) — state 2026-12-15: AnomalyDX11.exe links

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
- `ninja -C _build/linux -j4` builds the default target from scratch: all 29 static libs (incl. xrGame, xrRender_R4,
  LuaJIT via host buildvm) and `bin/AnomalyDX11.exe` (lld-link exit 0, GUI subsystem, manifest + resources from
  llvm-rc embedded). Not run on Windows yet: whether the exe starts is still to be checked on the PC.
- `all` (R1/R2/R3 libs) builds since 2026-12-16 (branch engine-mt-render: `typename` in xrRender/ResourceManager_Resources.cpp `reclaim`, the DX9 path R1/R2 compile). LTO (`--lto`) and PDB (`--pdb`) not tried.

## Measurements (CPX32: 4 vCPU, 8 GB RAM; LLVM 22, /O2 as in the .vcxproj, no LTO, no PDB)
- Clean build (`rm -rf obj lib bin gen`, `ninja -j4`): 7 min 34 s wall, 1599 s user + 198 s sys (2387 steps).
  Biggest single process (time -v max RSS): 502 MB; whole machine used at most ~1.6 GB RAM, swap 0. -j4 is safe.
- Incremental, one xrGame .cpp (Weapon.cpp): 3.9 s (compile + llvm-lib xrGame.lib + link).
  Actor.cpp: 4.4 s (ui/UIMotionIcon.cpp `#include "../actor.cpp"`, so it recompiles too).
- Link alone (lld-link, no LTO/PDB): 0.8 s, 344 MB.
- Header: touching xrCore/xrCore.h (in every PCH): 6 min 21 s, 1808 steps, max RSS 502 MB — almost a clean build.
  Touching xrGame/Actor.h: 3 min 14 s (421 .cpp files recompile).

## Fixes (2026-12-15)
Generator (gen_ninja.py):
- /Yu files whose include does not reach the creator's PCH header -> no PCH + /I<creator dir> (xrPhysics
  tri-colliderknoopc/*, dcylinder/*: dTriCylinder.cpp now 2 s instead of a multi-minute hang).
- -Wno-invalid-token-paste, -Wno-address-of-temporary (MSVC accepts both). -Wnon-pod-varargs deliberately NOT demoted.
- Missing /I dirs inside the repo are created (Windows resolves `..` lexically: xrGame/OpenAutomate/inc/../../x.h).
- SubSystem NotSet + WinMain in sources -> /subsystem:windows (lld-link sees `main` in lazy libjpeg.lib members).
- .sln ProjectDependencies -> implicit inputs of the link (giflib, lua51, imgui, ReShadeCompat are linked by name via
  #pragma comment / AdditionalDependencies; a clean build linked before they existed).
- out/lib is created before /libpath dirs are filtered by existence.
Source (MSVC build unchanged; clang-only parts under `#ifdef __clang__`): see commit "Build: source fixes so the
engine compiles and links with clang-cl" — typename/::template/template<> for dependent names and specialisations,
qualified member addresses, no non-const refs to temporaries, extern array declarations, braces around case blocks,
(void) in mixed void/u32 ternaries, include paths without trailing spaces, NVTT __attribute__, tbb enum underlying
type, luabind base-member def_readonly, IC dropped on three functions defined in .cpp files, explicit instantiation
of dx10StateCache::ClearStateArray. Earlier fixes (before 2026-12-15 evening): lj_def.h, xr_trims.cpp,
mezz_stringbuffer, Xr_ini.cpp, crc32.cpp, FactoryPtr.h, overload_rep_base.hpp.

Behaviour notes (differences a reviewer should know):
- shared_str passed to printf-style calls (ini_table_loader.h, player_hud.cpp, UITalkWnd.cpp, UIInvUpgradeProperty.cpp)
  now goes through c_str(): clang traps on non-POD varargs; MSVC passed the raw str_value pointer (garbage text).
- CPatrolPathParams::m_dummy is zero-initialised (was indeterminate).
- level_script.cpp get_pick: `R_ASSERT(tt >= 0, tt < TT_MAX)` -> `R_ASSERT(tt >= 0)`, exactly what MSVC compiled.
- ActorCondition_script.cpp ClearAllBoosters still clears a copy of the booster map (as with MSVC: the getter
  returns by value) — pre-existing bug, left as is.

## Open issues / next steps
1. Start the exe on the PC (Windows): copy bin/AnomalyDX11.exe next to the MSVC one, check it loads a save.
   Differences to expect: no PDB (add --pdb for crash dumps), CRT/STL the same (xwin MSVC 14.44).
2. Build `all` (R1/R2/R3) and the other solution configurations (DX11-AVX ...) if needed.
3. Try --lto (ThinLTO) and --pdb; measure link time and memory.
4. Pre-existing oddity: xrGame/ui/UIMotionIcon.cpp includes ../actor.cpp.
