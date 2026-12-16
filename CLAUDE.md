# CLAUDE.md — anomaly-coop

Co-op and multiplayer for S.T.A.L.K.E.R. Anomaly, built on themrdemonized's xray-monolith engine.
Personal notes (project state, decisions, test stands) live in a separate private repo; this file only covers what anyone working on the code needs.

## Branches and worktrees
Each branch is checked out as its own git worktree next to this folder (`xray-monolith-<branch>`; `coop` sits in `xray-monolith`).
- `main` — upstream `themrdemonized/xray-monolith`, branch `all-in-one-vs2022-wpo`. Never commit here.
- `coop` — the one main branch, everything that works goes here: engine networking in `src/xrGame/coop/`, Lua sync in `gamedata/scripts/coop_sync.script`, DLTX in `gamedata/configs/mod_system_coop.ltx`, Node server in `coop-server/` (protocol 28 on engine-ids32: 32-bit object ids; 29-30 on engine-replication: NPCs replicated by the server, player strings on change, actions per level), plus all of the merged branches below. Since 2026-11-05 it holds `shelter` (with `raid`), `timesync` (the server's clock), `launcher` (build id in HELLO, `-coop_auto`), `multiplayer` and `render`.
- `integrate` — where `shelter`, `launcher` and `multiplayer` were brought together before going into `coop` (2026-11-05); merged.
- `raid` — the Limansk raid: six level copies in one spawn pack (`tools/raid/`), scripted transitions. Merged into `coop` (via `shelter`).
- `shelter` — the group's own hideout on top of coop and raid: questline, floors and lifts, laptop apps, bar, trade, perimeter, AI vision. Merged into `coop`.
- `timesync`, `launcher` — the world's clock on the server; the launcher's game side (`launcher` is `timesync` plus it). Merged into `coop`.
- `multiplayer` — headless host (the sim master), joins from the journal, character saves, exit saves, one offline world, packaged server + bot, F10 admin window. Docs: `docs/coop/multiplayer.md`. Merged into `coop`.
- `render` — engine/render performance: render scale, `prof_spikes`, Lua GC step, optional PGO build (`tools/pgo/pgo.ps1`). Docs: `docs/coop/render.md`. Merged into `coop`.
- `dlss` — NVIDIA DLSS (`r__dlss_mode`): jitter, motion vectors, NGX; the SDK is fetched by `tools/dlss/get_dlss_sdk.ps1` (not in the repo). Docs: `docs/coop/render.md` §6. Merged into `coop` (its fixes via `fix-dlss`).
- `weapons` — weapon pack plan (`docs/coop/weapons.md`), no code yet.
- `rebalance` — hard-mode balance, no code yet.
- `engine-rework` — integration of the engine tasks for one PC test (not in `coop`): linux-build, engine-ids32, engine-replication, engine-mt-alife, engine-lua-to-cpp, engine-null-render, engine-crash-reports, engine-mt-render merged in that order (protocol 30). engine-static-analysis comes later: `git merge --no-ff origin/engine-static-analysis`, only CLAUDE.md conflicts (keep both sides' lines); then rebuild with clang and check `xrPhysics/PHSimpleCharacter.cpp` (step-up test) on the PC.
- `engine-release` — release candidate of the engine work (not in `coop`): engine-rework + engine-saves, engine-loading, engine-economy, engine-hands, engine-levels merged in that order (protocol 31, a new world). engine-static-analysis is not in it.

## Docs
- Plans, design, progress and test orders live in Notion, "Документация проекта" (https://app.notion.com/p/40ed89dbf39d81f68103c6060dceae0b). It is private, in the project owner's workspace; agents with Notion access use it.
- Code-bound docs stay in `docs/coop/`: `multiplayer.md`, `weapons.md`, `render.md`.
- New user-facing docs go to Notion, not into new `.md` files in the repo.

## Build
- A fresh worktree needs `git submodule update --init` (`src/3rd party/optick-git`) first, otherwise C1083 in optick/coop_logs.
- From `<worktree>\src`: `MSBuild.exe engine-vs2022.sln /m /p:Configuration=DX11 /p:Platform=x64` → `_build\_game\bin_dbg\AnomalyDX11.exe`.
- Copy exe + pdb into the game's `bin` (and `bin2` for the second instance); copy changed `gamedata` files into the game's `gamedata`. The games must be closed.
- Server: `coop-server/` — Node 24, no dependencies, `npm test`, port 7777, world data in `coop-server/data` (delete it to start the world over; back it up before tests).

## Code rules
- `.script` files are cp1251. Read and write them in that encoding.
- Anything tunable (balance, timings, radii) goes into `.ltx` so it can be changed during tests without a rebuild.
- DXML patches of `map_spots` must cover both `map_spots.xml` and `map_spots_16.xml`.
- Shelter UIs use the modern dark style from `ui_shelter_style.script`, never a retro look.
- New debug logging goes behind the existing co-op debug flag: one switch logs everything.

## Engine and script gotchas
- Frames (seqFrame) don't run while a level loads: per-frame networking is dead then; use `coop::wait_for_messages`.
- During level teardown the actor's whole inventory is detached: guard on `g_pGameLevel->bReady`.
- A load on the level that runs (`M_LOAD_GAME` -> `Game:QuickLoad`: a co-op world going back to a save, a death back to our own save) removes the level's objects with `bReady` still true: the actor's whole inventory is detached and Lua gets `actor_on_item_drop` for each. Co-op skips it via `coop::set_removing_objects` (engine) and `coop.level_running()` (Lua); before that every lone death sent the actor's things to the server as dropped on the ground, and the next death found them "elsewhere".
- Focus and cursor: never call `ClipCursor`, `SetForegroundWindow` or `SetActiveWindow` directly, use `xr_clip_cursor`, `xr_set_foreground`, `xr_set_active_window` (device.h): headless games never take the focus, a visible one clips only while it is in front. The render's `updateWindowProps` (HW.cpp, dx10HW.cpp, also under `-null_render`) used to call them directly.
- `Actor()` goes through `Level().game`, which is null while loading: use `g_actor`.
- Anomaly writes `.scoc` after the engine save hook.
- The `.scoc` is closed before the `.scop` (stand: .scoc 02.905, .scop 03.016): with whole-second mtimes it can be a second older; `try_pending_upload` allows that second, else about one autosave in ten was not uploaded.
- `-load` only works in a running game; use `start server(<save>/single/alife/load) client(localhost)`, with `main_menu off` first when in the menu.
- Players may stand off the AI grid: `level_graph().vertex_id()` is invalid then; use `vertex(u32(-1), pos)` (nearest, O(N)).
- Never call `getFS():file_list_open_ex` on a recursive path (`$game_data$`, `$game_meshes$`, `$game_shaders$`, `$game_textures$`...): it rescans and drops all loose subfolders from the FS. `fs:exist` is safe.
- An anomaly zone made by `alife_create` alone has no shape and crashes in `CCustomZone::CalcDistanceTo`. Give it a shape via `utils_stpk.get_anom_zone_data` / `set_anom_zone_data` (as `bind_anomaly_field.dyn_anomalies_spawn`), outside `coop.begin_shared`.
- After a crash Anomaly writes `fatal_ctd_save_N` as the newest save: don't load it, load the last real save.
- Object ids are `xr_object_id` (u32) since engine-ids32, but "no object" is still 0xffff (`OBJECT_ID_NONE`): never write `ALife::_OBJECT_ID(-1)` or `u32(-1)` for it, never test ids with `< 0xffff`. Ids go over the net as u32; MP-only GAME_EVENT_* packets stay 16-bit.
- STATE data keeps ids as u16 low words in the old place (scripts like utils_stpk parse STATE by offset); write/read ids there with `w_state_id`/`r_state_id` (object_id_state.h), which append the high words after the STATE fields.
- `[object_ids] limit` (mod_system_coop.ltx) is the id range new objects get. Never loop `for id = 1, 65534` over objects: walk `alife():object_ids(false, false)` (ascending ids, no actor, all of them; engine-lua-to-cpp converted the repo's sweeps, engine-replication coop_sync `world_set_up`). Luabind ignores C++ default arguments: pass both bools.
- NPC states (protocol 29) are deltas against the blocks the server sent (coop_npc.cpp `g_blocks`, coop-server/src/replication.js): a game keeps them across level loads and drops them only with the connection, else a reload on the same level hides the NPCs until the next full block (`npc_keyframe_ms`).
- The server passes states (PEER_STATE, NPCs) latest-wins on a backed-up link; anything else from the same sender drops the held ones, so a held state never comes after an event. New per-tick state messages must go through `out.state()` / be skipped when `out.backedUp()`, never plain `send`. Backed up is judged by the game's `M_ACK` (bytes handled): the OS send buffer can hold seconds of a slow link, so `socket.writableLength` alone never sees it.
- The game's M_ACK goes out behind whatever the game itself is sending: a bulk upload (logs, crash dumps: M_LOG) at full speed delays it on a slow uplink and the server holds that game's states (NPCs hidden after `npc_fresh_ms`). Bulk game->server data is paced (`[coop_crash_reports] upload_kb_s`).
- The server passes ACTOR_ACTION / COOP_HIT only to the sender's level (protocol 30); a new kind that changes the world for everyone (A-Life, grudges) must go into `WORLD_ACTIONS` / `WORLD_HITS` in coop-server/src/replication.js (by enum number), else other levels and the host never see it. A peer's model/item/faction come only when changed: SPeer::look keeps the last ones, `has_look` waits for the model.
- NPC path searches already run on the device's second thread (seqParallel, `mt_level_path`/`mt_detail_path`, off with `monster_stuck_fix 1`); `ai_mt_paths` moves them onto the TBB pool. Pool code never writes `CLevelGraph`'s access mask (one shared `xr_vector<bool>`) nor uses `ai().graph_engine()`, restrictions (`add_border`, `accessible`: lazy init), Lua, `::Random` or `Device.Statistic`: borders go through `CLevelGraph::access_overlay_scope`. Rules: `ai_path_jobs.h`.
- `stalker_movement_manager_obstacles::build_level_path()` no longer overrides `CMovementManager::build_level_path(bool)` (upstream 3497cea7 added the parameter): stalkers' obstacle-aware level path build is dead code; the path jobs replicate the base one.
- axr_main `intercepts` is mirrored by the engine (`xr_callbacks`, task 7): any new code that adds/removes listeners or changes their priority must call `native.changed(name)` (new callbacks: `native.bind`), or the native dispatcher keeps the old list.
- `CBulletManager::UpdateWorkload` runs in the second frame thread (`Device.seqParallel`, mtBullets) and calls the Lua bullet callbacks from there when they have listeners (upstream): don't add Lua state access in it; ask `script_callbacks_native::unused()` (an atomic counter).
- Render pool (TBB) tasks may only read shared state: `::Random` is one unsynchronised generator (HOM's re-test delay uses a per-thread one inside `CHOM::worker_scope`), `CalculateBones` and particle visuals stay on the main thread. Split coarsely (subtrees, chunks of hundreds): upstream dropped per-particle `parallel_for` for its overhead. Rules: comment above `CRender::mt_cull`.
- The server's journal is trimmed by byte marks: a world upload ends with u32 handled + u32 sent (`coop::save_marks`, this connection's message bytes two frames before the save), and the server drops exactly the changes up to them. Older games fall back to `journalOverlapMs` (60 s), which replays changes the save already has: each logs "remote death/release/move ... no such ..." on the next join (145 after an exit save).
- "Unconventional M_SPAWN received" right after leaving co-op is harmless: objects made in `coop::on_leaving_level` reach the client after `CLevel::net_Stop` set `bReady = false`, and go with the level.
- xrCore `crc32()` is not portable: SSE4.2 CRC32C where the CPU has it, a table CRC otherwise; never store it in files or send it. Saves use `save_file::crc32_ieee` (the same as zlib and coop-server `save_parts.js`).
- `rtc_decompress` is unchecked `lzo1x_decompress`: a damaged save crashed the game. Saves are read through `save_file::read` (`lzo1x_decompress_safe`, sizes and CRCs checked) and refused with a reason, never a crash.
- Saves in parts (`XRS2`, `save_file.h`, `[save_format]` in mod_system_coop.ltx) need protocol 31: older builds can't load them; `parts = false` writes the old one-piece layout. Old one-piece saves have no checksum: damage there shows only if the LZO data breaks.
- The co-op ACK counts every message read off the socket (`m_received_bytes`, worker thread), not the ones handled: messages dropped (world download, a departed player), held for later or kept off the inbox (TIME, PONG) were never counted, the ACK fell behind for good and the server held back all states for that game (no players or NPCs for 30 min). The server also takes a game whose ACKs keep coming yet stay over `inflight_kb` behind for `[net] ack_stall_ms` as caught up, and logs it.
- `coop_progress` puts our worn things back by id and section: after a death the world goes back to an older save and an id can be another thing (a bolt moved into the pistol slot crashed `CInventory::Update`, null HUD item).
- Join race: WELCOME can come before the main menu exists (logo video); `coop_on_character_needed` then waits for the menu's first update (`modxml_coop_menu.script`), otherwise nobody asks again and the client stays in the menu.
- Headless games (`-null_render`, `-coop_host`) never clip the cursor or take the focus (`xr_clip_cursor`, device.h): a hidden 640x480 window trapped the player's cursor.
- A bone callback runs right after its own bone, before its children; siblings follow in bone order. To correct a leaf computed earlier (l/r_forearm_twist from the hand's callback) also set its `mRenderTransform = mTransform * m2b_transform`. Callbacks also run on copies (`Bone_GetAnimPos`): compare the instance with `LL_GetBoneInstance(id)` before touching other bones. To chain onto a bone that already has one (player_hud's thumb), give it back its own `callback_param` while calling it.
- `CInifile` caches files by path (DLTX cache): re-reading an edited .ltx at run time needs `CInifile::InvalidateCache(path)` first. A section's lines come back sorted by name, not in file order.
- `IKinematicsAnimated::LL_MotionDefName_dbg` and `IRenderVisual::getDebugName` exist in DEBUG builds only; a motion's name: search `LL_MotionsSlot(slot).motion_map()` for its index.
- HUD hands (all 186 `wpn_hand_*`, one 42-bone skeleton): the bind pose is not a flat hand and finger frames flip between joints, so flex axes and signs come from data (`tools/hands/gen_curl.py` -> `hud_hands.ltx`).
- `xrGame.vcxproj.filters` has raw CR bytes inside some filter names: edit it byte for byte (Python `newline=""`), never through text mode.
- `coop.clock()` is a double of game ms (~6.4e13): Anomaly's `printf` with `%d` shows it as a negative 32-bit number; format it with `string.format("%.0f")`.
- `Memory.mem_usage()` and `stat_memory` walk the whole heap under its lock: 0.2-0.6 s each with a level loaded (more under Wine). Never put them on a load/save path; loading prints them only with `load_mem_stats 1` (task 12).
- `CXml::Load` expands `#include` text per load and reuses each include's text within that load (character_desc_general.xml: 42000 includes). Anything that makes an include's expansion depend on more than its name (path, CXml state) must drop that cache. DXML (`_G.COnXmlRead`) then parses each XML again in Lua: main menu ~4 s of the start.
- `src/xrServerEntities/xml_str_id_loader.h` is UTF-8 (most engine sources are cp1251/ASCII): edit it as UTF-8.
- After a lone death the server takes the world back (M_WORLD_RELOAD) while the old level still runs until the download loads: nothing it does may reach the others (a trader restock there released and re-made ~450 things with local-generator ids, "remote spawn ... id already taken"); `coop::world_left_behind()` gates `should_send`.
- A world reload replays the journal onto the world's save: our own blocks then look free where our earlier things are still to be replayed, and a shadow made mid-replay took one of those ids. The journal's spawn ids are held (`hold_for_journal`) from download to the end of the replay.
- An NPC's bolt is each game's own (`CInventoryOwner::spawn_supplies` on every net_Spawn, a local object, never saved): bodies drop it in co-op (`release_own_bolts`) and a body coming online gets none, or games disagree about what a body holds.
- Anomaly's Lua `printf` formats `%d` wrongly (prints `%d` or a wrapped number): use `%s`.

## Linux build (dev server, clang-cl + lld-link)
- Generator: `python3 tools/linux-build/gen_ninja.py` then `ninja -C _build/linux -k 0`; state and next steps in `tools/linux-build/STATE.md`.
- The repo and the xwin SDK must sit on a case-insensitive file system (ext4 casefold volume /srv/cf): sources include `PSAPI.h`, `StdAfx.h` etc.; xwin case symlinks collide on casefold, so splat with `--disable-symlinks --copy`.
- A new worktree on /srv/cf: the volume's root belongs to root, so `sudo mkdir` + `sudo chown dev:dev`, then `chattr +F` on the still empty dir (casefold is set per directory and only on empty ones), then `git worktree add` into it.
- Static analysis (`tools/static-analysis/run.sh`, findings-*.md): use a `--no-pch` compile DB (`gen_ninja.py --no-pch --out _build/sa`, `ninja -t compdb`); failed R_ASSERT/FATAL are `analyzer_noreturn` only under `__clang_analyzer__` (xrDebug.h), otherwise many reports are paths after a failed assert.
- clang typo correction turns MSVC-style dependent-base types (`const_reference` in xr_vector) into `std::is_reference`: build with `/clang:-fno-spell-checking`.
- `or`/`and` used as method names (_flags): needs `/permissive` (no C++ operator names) for projects without ConformanceMode.
- Release code requires `_CPPUNWIND` undefined (xrCore.h) but 3rd-party headers use try/throw: projects with ExceptionHandling=false build with `/EHsc /U_CPPUNWIND`.
- MSVC-only constructs fixed in source: pointer `> 0` compares, temporaries bound to non-const refs, copy-init through two conversions, member specialisations without `template<>`, explicit instantiation of std:: templates inside another namespace, SSE4.2 intrinsics without the target attribute.
- PCH: a `/Yu` file whose `#include "stdafx.h"` does not reach the creator's header (xrPhysics/tri-colliderknoopc, dcylinder) is built without the PCH plus `/I<creator dir>` (the generator does it); with the PCH clang hangs for minutes.
- Finding narrowing after a type change: `gen_ninja.py --only-warning implicit-int-conversion`, build before and after, diff the warnings by (file, message, source line); new ones are truncations.
- New worktrees under /srv/cf need `sudo mkdir <dir> && sudo chown dev <dir> && sudo chattr +F <dir>` first (the volume root isn't writable, +F makes it case-insensitive).
- clang `-fms-compatibility` still wants `typename` in most dependent declarations (`xr_vector<T>::iterator I = ...`, `X i = ..., e = ...`), `::template` before dependent member templates (`CHelper<T>::template f<...>`, `Foo<_vertex>::template _vertex` as template template argument) and `template<>` before members of specialisations (`class_exporter<Fvector>::script_register`, mixed_delegate macro).
- Errors clang only demotes by flag: `-Wno-invalid-token-paste` (`a ## [`), `-Wno-address-of-temporary`. Never demote `-Wnon-pod-varargs`: clang then emits a trap; pass `shared_str` to printf-style calls via `.c_str()`.
- clang 22 rejects out-of-range enum constants in constant expressions even with `-Wno-enum-constexpr-conversion` (tbb `kind_type(bound+1)`): give the enum a fixed underlying type.
- Windows resolves `..` in include paths lexically: `"../../script_game_object.h"` works through the non-existent /I dir `xrGame/OpenAutomate/inc`; the generator creates missing /I dirs. Windows also ignores trailing spaces in `#include "x.h "` (fixed in source).
- NVTT `DefsVcWin32.h` defines `__attribute__(X)` away, which breaks clang's own intrinsic headers: kept under `#ifndef __clang__`.
- MSVC deduces `class_<Derived>::def_readonly(&Derived::base_member)`; clang needs the base-member overloads added to luabind `class.hpp` (under `__clang__`).
- `IC` functions defined in a .cpp and called from other TUs link under MSVC only because it leaves an out-of-line copy; clang inlines them all (CVisualMemoryManager::current_state/mask, CALifeMonsterBrain::smart_terrain: IC dropped). Same for templates defined in a .cpp (dx10StateCache::ClearStateArray: explicit instantiation).
- lld-link counts `main` in lazy archive members (libjpeg.lib tools) and picks the console subsystem: the generator passes `/subsystem:windows` when SubSystem is NotSet and the sources have WinMain.
- xrCore's global `IC operator new/delete` (xrMemory.h): clang emits no out-of-line copy and calls the C++14 sized delete, so every un-inlined delete (818 xrGame objects, deleting destructors) and all of OpenAL/NVTT/CxImage went to msvcrt's new/delete and freed xr pool memory with the CRT (Wine: ~25 000 rejected HeapFree a second, a leak; Windows: heap corruption). Under `__clang__` they are `__attribute__((used))` plus sized forms; check: `grep '??3@YAXPEAX_K@Z' AnomalyDX11.exe.map` must name an engine object, not msvcrt, and `WINEDEBUG=warn+heap` shows no `unsafe_block_from_ptr`.

- No GPU (Linux server, Wine): run with `-null_render`; Wine 9's own d3d11 fails at `IDXGISwapChain3` QueryInterface. Wine needs an X display even then (DirectInput): one Xvfb for all games.
- OpenAL without a sound card ends the game ("Can't create sound device"): set `ALSOFT_DRIVERS=null` (coop-server sets it for the host, on Windows too: the null backend is in the static OpenAL Soft). Never `-nosound` for hosts, bots or stands: it stalls the script time-event queue ~10 s after load (`sound_ambient`); zero volume in user.ltx instead. The default `snd_cache_size` is 512 MB of RAM: bots use 8.
- A fatal error early at start used to hang: the crash handler's Lua stack made the AI space via `ai()` and failed again; now skipped until the script engine exists. Under Wine `MiniDumpWriteDump` never returns: no mini dump there.
- Crash addresses from the Linux build: `_build/linux/bin/AnomalyDX11.exe.map` (lld `/map`) + `WINEDEBUG=+seh` (`dispatch_exception ... addr=`).
- A new worktree under /srv/cf needs its own casefold flag: `sudo mkdir <dir> && sudo chown dev: <dir> && sudo chattr +F <dir>` before `git worktree add` (only an empty dir takes +F); without it ninja stops on `xImage.cpp ... missing`.
- With `NO_BUG_TRAP` (build_config_defines.h) `USE_OWN_MINI_DUMP` was never defined, so the game wrote no mini dumps at all; now always on (xrDebugNew.cpp), R_ASSERT/FATAL dump their own `RtlCaptureContext` under code `0xE0000F01`. Crash dumps: `coop-server/tools/crashes.js`, symbols per build `tools/symbols.js add`.
- The clang exe runs under Wine 9 (Ubuntu apt) with `-null_render`: Xvfb display, `ALSOFT_DRIVERS=null`, prefix `~/.wine-bots`; Wine's builtin msvcp140/d3dx/d3dcompiler are enough, only `sdk/binaries/*.dll` go next to it.
- On Linux coop-server starts the host through `wine` (`host.js`): run the server with DISPLAY (Xvfb) and WINEPREFIX set, `[host] args = -null_render`.
- Wine games of one prefix share one wineserver and its desktop window: all of them need the same DISPLAY (another Xvfb gives `BadWindow` on `X_UnmapWindow` and the game dies), and `run_bots.sh`'s closing `wineserver -k` ends every game of its prefix. Host and bots in different prefixes (e.g. `~/.wine-bots` and a copy `~/.wine-bots2` for `run_bots.sh`).
- clang drops `this == 0` checks the engine relies on (Shader::equal, DetailManager, operator_abstract): the generator passes `-fno-delete-null-pointer-checks`. Stack buffers that leave their scope (alife_object.cpp `spawn_loadout<N>`) read garbage under clang where MSVC got lucky.
- A new world on a server with no host save: a null-render game with `-start "server(all/single/alife/new)" "client(localhost)"` (last on the command line) and `[character_creation]` (new_game_faction, new_game_loadout...) in `gamedata/configs/axr_options.ltx`, then `save` and `coop_connect <server> <name> <save>` upload it as the world. A `start` line in user.ltx runs before the menu exists and crashes.
- Gamedata for a server install: take it from git with `git -c core.autocrlf=true archive HEAD gamedata` so it matches the release byte for byte (the release is a Windows checkout, CRLF); a Linux checkout differs in 2000 files only by line ends.
- Hung game under Wine: `printf 'bt all\nquit\n' | WINEPREFIX=... winedbg`, then the frames `0x14xxxxxxx` through the `.map` (Rva+Base column).
- ModDB (downloads of the base game) answers 403 with a Cloudflare challenge to the dev VPS: base game files have to come from the PC (rsync), not from ModDB.
- Base game files come from the PC: `tools/server-upload/upload-to-dev.ps1` (PC) then `finish-on-server.sh` (server). Windows' OpenSSH 8.1 scp uses the legacy protocol (remote paths go through the shell) and sftp `put` globs local names (`[` in pack names): files go by scp into a plain folder `.upload/in/` and the server-side `upload_helper.py` moves them into place after a sha256 check.
- An unreadable db archive (e.g. a truncated upload) ends the game under Wine before it writes any log (exit 1, no xray log): check db/ first (`finish-on-server.sh` checks sha256).
- PowerShell 5.1 reads a .ps1 without BOM in the ANSI code page: scripts with Russian text are saved as UTF-8 with BOM. In PS, `"$name:"` is a scope-qualified variable (parse error): write `"${name}:"`; `@($i + 1, $x)` is `$i + (1, $x)`.
- `comm` after `LC_ALL=C sort` needs `LC_ALL=C` itself, else "not in sorted order" and wrong results.
- Level compilers (xrLC, xrDO_Light): not in the monolith; `tools/levels/compilers_src.py` exports abramcumner/xray16 1.7.0.5 + `tools/levels/patches`, built by gen_ninja.py `--sln <dest>/compilers.sln --config Release`; stand `tools/levels/stand_setup.sh`, runs `tools/levels/run_compiler.sh`, test level `tools/levels/make_test_level.py`. OpenXRay master dropped the compilers (last in tag 2188).
- abramcumner's x64 compilers keep a `base_Face*` in `CDB::TRI::dummy` (u32) and read it back as 8 bytes (upper half = next triangle's vertex index): crash after "Building rcast-CFORM-mu model" wherever heaps sit above 4 GB (always under Wine). Patch 0002 stores face indices (`face_ptr_to_dummy`/`face_dummy_to_ptr`); xrDO/xrAI read build.cform with a 24-byte TRI stride though xrLC writes 16 (fixed there too).
- Wine builtins the compilers miss: concrt140 `_Cancellation_beacon::_Confirm_cancel` (nvtt.dll via DXT.dll, lightmap compression: abort and a 370% CPU hang) and d3dx9_43 `D3DXOptimizeVertices` (OGF export): native DLLs from the VC++ and DirectX June 2010 redists (stand_setup.sh), `WINEDLLOVERRIDES=concrt140,d3dx9_43=n,b`.
- Wine's crash dialog waits for a click forever: `HKCU\Software\Wine\WineDbg ShowCrashDialog=0` in the prefix; and `winedbg --auto` (AeDebug Debugger) hangs after a crash, keeping the process alive: delete that value (stand_setup.sh).
- The CoP xrCore (compilers) reads Anomaly's db archives directly: stand with Anomaly's fsgame.ltx and `db` -> the game's db gives shaders_xrlc.xr, gamemtl.xr and textures\*.thm.
- gen_ninja.py: an empty `<ExceptionHandling />` means off (/EHsc /U_CPPUNWIND); DLL projects link with `/implib:` and the walk over references stops at a DLL (its import lib only); a `/Yu` file whose `stdafx.h` resolves to another project's header is compiled from a copy in gen/pch_shadow with the creator's dir first; `tools/linux-build/shim/include/typeinfo.h` stands in for the old MSVC `<typeinfo.h>`.
- Since engine-levels the engine build.ninja is not byte-identical: every compile gets `/imsvc tools/linux-build/shim/include` (only `typeinfo.h`, no engine file includes it) and an unused `copy` rule; the objects are the same, but the first build after the change recompiles everything.
- xrCore's global `IC operator new/delete` (xrMemory.h): clang emits no out-of-line copy of them and calls the C++14 sized delete, so un-inlined references bind to the CRT's new/delete (HeapAlloc/HeapFree) and get mixed with xr pool memory: heap corruption (compilers: crash at "Destroying deflectors" on bigger levels). Compilers' patch 0001: `__attribute__((used))` + sized forms under `__clang__`. The monolith has the same operators: its clang `AnomalyDX11.exe.map` binds `??2@YAPEAX_K@Z`/`??3@YAXPEAX_K@Z` to msvcrt's new_scalar/delete_scalar_size.
- Old VC sources rely on `/Zc:forScope-` (a for-variable used after its loop): hoist the declaration; clang-cl has no switch for it.
- IX-Ray's xrLevelBuilder (GUI, SDL3/ImGui) does not start under Xvfb/Wine without a GPU (wined3d texture map crash): not usable on the server.

## Testing
- Lua syntax without the game: compile each `.script` with `lupa.luajit21` `loadstring` (decode cp1251).
- Native Lua helpers vs their Lua originals (task 7): `tools/lua-to-cpp/run.sh` (apt `luajit libluajit-5.1-dev`; the repo's luajit-2 tree has no Linux makefile). It loads the real axr_main/_g_patches with stubs.
- Engine self-test: `tools/coop_selftest.script`, copied into the game and run with `-coop_selftest`.
- Path jobs harness: `tools/mt_paths_harness/run.sh` (clang-cl, Wine) runs the engine's A* and access overlay on a synthetic grid, old way vs pool. Engine A* pitfalls: the generic path manager's `get_value` reads `best_node_index`, a pointer to a temporary (`best.index()` returns by value), so a graph's `value()` must not need the vertex; the vertex pool is 64K (65500 visited at most).
- Automated runs: always start players with `-coop_pick_save exit|personal|newest` (`ui_coop_saves.script`), otherwise a character with an exit save and one of its own waits on the "which save" window for a click.
- Two instances on one PC need two exe folders (`bin`, `bin2` + `fsgame2.ltx` with its own appdata): the single-instance mutex is per exe folder.
- Test user.ltx: `g_always_active on`, `keypress_on_start off`, otherwise the games wait for a key and actor updates never run.
- Logs are buffered: run `flush` in the console, or close the game with CloseMainWindow, not by killing it.
- A game that finished loading in the background can stick on "Пауза": Esc twice.
- Never close or overwrite a game instance or saves the user is playing with; back up saves before tests.
- Server without the game: `coop-server/bench/netsim.js` simulates games in the engine's byte layouts; `npm run bench:net [-- --old|--busy|--crowd]` measures what each game receives.
- coop-server tests: an assert failing with a socket open hangs `node --test` (server.close waits for it): close every client in `finally`. Loopback TCP takes ~10 MB in kernel buffers before Node's `writableLength` grows: backlog tests need that much.
- coop-server anti-cheat (`[anticheat]`, anticheat.js): never check a new object's id against the sender's leased id blocks — a character going back to a save makes its things again with their old ids (`restore_things`), some from other players' blocks. Its item check runs after the take race's: the second take of a race is no cheat. A refused money transfer is lost (the sender's game takes the money before sending), so the limits go to the games in SETTINGS (`ac_money_*`, only when on) and coop_trade.script never sends more.
- On the dev server `grep` is ugrep with `--ignore-files`: big test files show as "binary file matches" or nothing; use `command grep -a`.
- Server tests (`node --test`): destroy client sockets in `finally`, or a failed assert leaves one open and the run hangs instead of failing.
- coop-server tests with made-up dates must fix every file time they depend on (`fs.utimesSync`): a file left at "now" sorted differently once the clock passed the made-up dates (crashes.test.js "crashes grouped").
- ltx values lose their spaces (`step = console, save x` reads "savex"): a bot's console step takes the command and its argument as two values (`console, save, x`).
- Save size and time: `tools/saves/bench.sh` (offline, the stand's game, scenario coop_bot_savebench), `tools/saves/scop.py` shows a save's parts and how many are new against another save.
- `level.press_action`/`hold_action` take a DIK code (`bind_to_dik(key_bindings.kFWD)`), not an action id; walking needs `hold_action` every frame.
- While the main menu is open `actor_on_update` does not run: a menu devcmd needs a hook on the main menu's `on_first_update` plus a wrapper of `UILoadDialog.Update`.
- The game's load error window is `CUIMessageBoxEx` (not Win32 `#32770`): its OK can't be pressed without the mouse; hide it from Lua with `HideDialog`.
- A headless game (MainWindowHandle 0) doesn't close with CloseMainWindow: post WM_CLOSE to all windows of its process.
- `-cdb_cache` gives no gain on an NVMe PC (the tree is built in the background anyway).
- The game's language is `[string_table] language` in `gamedata/configs/localization.ltx`.
- The `[ai_mt_paths]` summary ("N differ") is printed only with `coop_debug 1`.
- A death back to our own save goes through the same-level load (`Game:QuickLoad`) only when the world's save has its actor on our level: a world kept by a player's game (no host). With a host its ghost stands on fake_start, the load is a full reconnect, and the lost-things bug of 2026-12-16 never showed; reproduce such things without a host (a bot's `quit` uploads the world with its actor on its level).
- Test clients open directly on the 2nd monitor with `vid_monitor <name>` in their user.ltx (`Auto` picks the monitor under the cursor).
- Tests on the PC never move the system cursor or send global input (the player may be using the PC); test windows go to the 2nd monitor with `SetWindowPos(..., SWP_ASYNCWINDOWPOS)` and an explicit size.
- Before adding game instances on the PC check the commit limit: a visible client with `texture_lod 0` takes ~9 GB private; `texture_lod 2` + `snd_cache_size 8` ~6.5 GB, then 2 clients + 2 bots fit on the PC.
- No `g_god` console command in this build.
- The world goes up to the server periodically only from a host (`[host] autosave_minutes`); without a host only on exit or a level change.
- coop-server takes its config path as the first argument (`node index.js <cfg>`); with `[host] game_dir` set it starts the host itself.
- Save files put into savedgames while the game runs are not seen ("Cannot find saved game", `valid_saved_game` false): make damaged copies before the launch.
- `ui_load_dialog.UILoadDialog()` made from Lua opens with an empty list: call `list_box:RemoveAll()` and `FillList()`.
- PC tests without the mouse: the load error window is read via EnumChildWindows (`#32770` -> `Static`), OK via PostMessage `BM_CLICK`.
- A cursor/focus logger must re-read VirtualScreen every round: monitors can change.
- The load window without a GPU: a `-null_render` game still makes Lua UI windows; a script makes `UILoadDialog`, picks an item (`list_box:SetSelectedIndex`) and calls `OnButton_load_clicked` (stand `/srv/cf/anomaly-test-live/loaddlg`, `run.sh`).
- Anomaly's Lua `printf` doesn't do `%.1f` (or 64-bit `%d`): build the text with `string.format` first.
- `modxml_*` `on_xml_read` runs before the main menu exists; `on_game_start` only with a game loaded. `-nosplashwindow` skips the splash.
- coop-server `max_players` lives in `data/settings.json` `rules.max_players`; a pre-made settings.json must list the factions.
- A fresh worktree needs `src/3rd party/nvngx_dlss` (copy it or run `tools/dlss/get_dlss_sdk.ps1`) before the first build; if built without it, touch dlss.cpp and rebuild.
- `start server(all/single/alife/new)` needs `new_game_map` next to `new_game_faction` in `[character_creation]` of axr_options.ltx.
- Loading an incompatible save exits the game after OK: never in automated runs.
- An empty world is seeded without clicks via `-coop_connect` plus a bot `save` step (`-coop_bot`); a test copy of the game without copying db\ points `$arch_dir$` in fsgame.ltx at the original.
- HUD/bone work without a video card: a `-null_render` game still runs `player_hud::update` and the bone callbacks; `tools/hands/run_stand.sh` loads a save on its own stand (links to the game, own appdata) and runs console checks from a script. Anomaly slots for `activate_slot`: 1 knife, 2 pistol, 3 rifle. Pure bone math: `tools/hands/harness/run.sh` (clang-cl exe under Wine on the game's own animations).
- Bots on the stand: `[coop_bot_death]` dies once (`die` step: back to its own save, the world again, things put back) and goes on walking and travelling.
- A death back to our own save restarts the scripts (bot `step` is 0 again): the bot resumes from `coop_bot_resume.txt` after `travel` and `die` steps. With other players on the level the actor is only downed (`downed_time`): the `die` step waits until it dies or is helped up.
- A released object's id is free in xrServer's id generator at once, but its client object lives until it is destroyed: anything that counts or hands out free ids in co-op must skip ids `Level().Objects.net_Find` still has (`usable_ids_in_block` in coop_ids.cpp); a burst of releases once got a whole block leased that had no usable id.
- The stand's game (`/srv/cf/anomaly-game-live`) has CRLF gamedata, the worktree LF: `cmp` calls every file different; compare with CR stripped, or take the overlay from `git diff --name-only <release commit> HEAD -- gamedata`.
- Loading numbers taken before 8ccd5f27 (clang new/delete) are inflated: engine-rework's start to load 21-22 s -> 17 s, save 15 -> 11.5 s, transitions 16-18.6 -> 9-10.5 s on the same bench. Compare only builds that both have the fix.
- Loading times (task 12): `tools/loading/bench.sh <tag> <exe> [cold] [args]` loads the Cordon save `bench_esc` offline under Wine with `-null_render` and plays `[coop_bot_loadbench]` (Cordon -> Garbage -> Cordon); `report.py` splits the log by stage. Null render has no texture/shader/GPU work: that part is measured on the PC only. Run-to-run spread ~0.5 s.
- `log_timestamps 1` applies only once user.ltx is read: earlier start lines have no time; time them with `LOAD_TIMER`.
- perf under Wine: the exe has no symbols for perf, use the lld `.map` (`tools/loading/perf_stages.py`). `perf record -k realtime` fails with tracepoints ("wrong clockid"): use `-k monotonic`. A root perf.data needs `sudo perf script -f`. Stop perf by its pid: `pkill -f "perf record ..."` matches its own sudo/shell and breaks the run.
- A Windows foreground lock can keep a visible test client launched from a background process from taking the focus at all: «no focus grab» in such a run is not proof of the guard; the guard itself is read from device.h (xr_set_foreground / xr_set_active_window / xr_clip_cursor).
- On the dev server a game without `-null_render` dies at start in CHW::CreateDevice (`QueryInterface(&swapchain3)`): Wine's own wined3d has no IDXGISwapChain3 and there is no DXVK there; render-mode runs (a host with a render device) are measured on the PC or the live host.

## Git
- Commit as the configured git user. No AI attribution anywhere: no Co-Authored-By trailers, no "Generated with" lines, no AI mention in messages, PRs or branch names.
- Commit subjects follow the existing style: `Area: what changed, in plain words` (Engine, Co-op, Shelter, Server, Docs...).
