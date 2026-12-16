# Static analysis round 2: ALife, xrServer, xrServerEntities, network, coop (2026-12-16)

On engine-rework (coop + ids32 + replication + mt-alife + lua-to-cpp + null-render + crash-reports + mt-render + round 1).
clang-tidy 22 over 177 xrGame-project files: `alife*`, `xrServer*`, `xrServerEntities/*`, `coop/*`, `Level_network*`,
`game_sv*`, plus the round-1 deferred `object_actions.cpp`, `inventory_item.cpp`.
Filtered as noise: bugprone-throwing-static-initialization, bugprone-unchecked-string-to-number-conversion.
Not listed one by one (intended): virtual-near-miss 13 (CWeaponKnife helpers), parent-virtual-call 6 (STATE_Read chains,
object action initialize chains), integer-division 2.

| Where | Check | Verdict | Notes |
|---|---|---|---|
| alife_update_manager.cpp:238 (change_level) — round 1 deferred | NullDereference | **bug, fixed** | Actor with a holder id whose object is gone (vehicle released while "in" it): `objects().object(id)` only asserts in debug and returns null in release, then `holder->m_tGraphID`. Looked up with no_assert, holder used only when found (save and restore). |
| alife_update_manager.cpp:307 (load) | CallAndMessage | **bug, fixed (defensive)** | `g_pGameLevel` is checked a few lines above, then `g_pGameLevel->name()` unconditionally for the load title. Guarded the same way. |
| object_actions.cpp:830 — round 1 deferred | CallAndMessage | **bug, fixed** | `ActiveItem() == m_magazined` is true when both are null (no active item, action for a non-magazined item), then `m_magazined->StopedAfterQueueFired`. Checks `m_magazined` first. |
| Level_network.cpp:136 (net_Stop) | CallAndMessage | **bug, fixed** | Typo: `if (g_tutorial2 && !g_tutorial->Persistent())` — tested the wrong sequencer and crashed on disconnect when only the second one runs. Now `g_tutorial2->Persistent()`. |
| Level_network_spawn.cpp:120 (g_sv_Spawn) | CallAndMessage | **bug, fixed** | `Objects.Create` returns null for an unknown class; the failure branch then called `O->net_Destroy()`. Now only the "Failed to spawn entity" message for null. |
| game_sv_base.cpp:1158 (parse_level_version) | sizeof-expression | **bug, fixed** | `map_ver += sizeof(map_ver_string)` where `map_ver_string` is `LPCSTR "ver="`: 4 on the original 32-bit engine (coincidentally right), 8 on x64 — the version was read 4 characters too late. Uses `xr_strlen`. Only server options with `ver=` (MP / non-alife start) reach it. |
| xrServerEntities/PropertiesListTypes.h:825 — round 1 deferred | string-constructor | **bug, fixed** | `return 0` as `xr_string` (std::string from nullptr, UB) for an unknown token value. Returns an empty string. Editor property lists only. |
| inventory_item.cpp:665 (net_Export) — round 1 deferred | uninitialized.Branch | not fixed, MP only | Returns early for single game type (Anomaly and co-op); the uninitialised `State` is reachable only in MP modes. |
| alife_online_offline_group.cpp:359 | CallAndMessage | false positive | `_alloca` array filled with exactly `m_members.size()` ids before the loop. |
| xrServer_process_event.cpp:131 (GE_TRANSFER_AMMO) | NullDereference | theoretical, MP | `receiver` comes from the event's own id; MP ammo transfer only. |
| game_sv_deathmatch.cpp:765, game_sv_mp.cpp:278, :1359 | NullDereference / loop | not relevant | MP game modes, unused in Anomaly. |
| coop/coop_world.cpp:989 (give_item) | NullDereference | false positive | `item` is `smart_cast` of `object`: non-null item implies non-null object. |
| coop/coop_projectiles.cpp:366 | CallAndMessage (uninitialised) | false positive | `Fquaternion::set(XFORM)` writes all fields (same as round 1, _quaternion.h). |
| coop/coop_props.cpp:201, coop/coop_puppet.cpp:188 | too-small-loop-variable (u16) | harmless | Physics sync elements of one object, actor motion names: far below 65536. |
| coop/coop_facts.cpp:148, xrServerEntities/script_ini_file_script.cpp:123 | suspicious-string-compare | intended | `if (strncmp(...)) continue;` prefix tests. |
| coop/coop_save.cpp:346 → _bitwise.h | BitwiseShift | see findings-xrCore.md | iFloor/iCeil: UB shifts for huge values; replacement needs a PC perf measurement, not done. |
