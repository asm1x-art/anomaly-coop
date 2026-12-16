# Static analysis: xrGame without ui/ (2026-12-16)

clang-tidy 22 over 911 xrGame files outside `ui/` (the UI is in findings-xrGame-ui.md): weapons, inventory, HUD,
actor, script bindings, physics objects, `ai/` (monsters, stalker actions; not ALife). Not analysed on purpose:
`alife*`, `xrServer*`, `xrServerEntities/`, `coop/`, `Level_network*`, `game_sv*` (engine-ids32 is reworking them);
reports that reached those files through headers are listed as «отложено».

Filtered as noise: bugprone-throwing-static-initialization, bugprone-unchecked-string-to-number-conversion.
Bulk classes judged intended, not listed one by one: bugprone-parent-virtual-call (26: calls that skip the parent's
override on purpose), bugprone-virtual-near-miss (27: CWeaponKnife GetHit1Power/GetHit2Power… and similar separate
methods), bugprone-integer-division (10: monster/controller timings and UI grids in whole units), bugprone-float-loop-counter
(9: sight/camera sampling loops), too-small-loop-variable (4: u8/u16 counters over small lists).

| Where | Check | Verdict | Notes |
|---|---|---|---|
| WeaponStatMgunBarrel.cpp:303 (CWeaponStatMgun::Barrel) | StackAddressEscape | **bug, fixed** | `for (auto i : m_barrels) … return &i;` returned the address of a loop copy that dies at return: `BarrelRPM` read a dead stack object. Iterates by reference now. |
| script_game_object3.cpp:770, :784 (GetObjectVisibleDistance, GetObjectLuminocity) | CallAndMessage | **bug, fixed** | Lua errors "wrong parameters" / "cannot access class member CCustomMonster" were logged and the code went on to dereference the null pointer (crash instead of a script error). Return 0 after the message. File also touched by engine-ids32 (other functions, merges cleanly). |
| script_game_object3.cpp:1176 (set_movement_selection_type) | CallAndMessage | **bug, fixed** | Same pattern for a non-stalker object. Returns after the message. |
| level_script.cpp:2595 (update_pda_news_from_uiwindow) | NullDereference | **bug, fixed** | "cannot get news from pItem" was logged, then the search lambda read `news->receive_time`. Returns after the message. File also touched by engine-ids32 (other functions). |
| object_actions.cpp:830 | CallAndMessage | possible, отложено: ветка engine-ids32 | `ActiveItem() == m_magazined` is true when both are null, then `m_magazined->StopedAfterQueueFired`. Needs `m_magazined &&`. |
| inventory_item.cpp:665 (net_Export) | uninitialized.Branch | multiplayer-only, отложено: ветка engine-ids32 | `SPHNetState State` is left uninitialised when the item has no sync element; only the MP export path. |
| PropertiesListTypes.h:825 | string-constructor | editor-only, отложено (xrServerEntities) | see findings-xrGame-ui.md. |
| alife_update_manager.cpp:238, :304 | NullDereference / CallAndMessage | отложено: ветка engine-ids32 (ALife) | Holder object looked up by id without a null check (`holder->m_tGraphID`); report reached via headers. |
| game_cl_teamdeathmatch.cpp:435, :446, :462, :659; console_commands_mp.cpp:308 | CallAndMessage / garbage value | not relevant | Multiplayer game modes, unused in Anomaly. |
| ShootingObject.cpp:258, WeaponStatMgunBarrel.cpp:96, :162 | CallAndMessage | false positive | `UpdateParticles` destroys only a stopped, non-looped, dead effect; a freshly created one is alive (`m_iLifeTime` starts > 0), so `Play` never sees null. |
| script_attachment_manager.cpp:1049…1173 (6), script_game_object.cpp:1422…1587 (6) | NullDereference | false positive | `get_children()` and `get_children_invisible()` are both null (plain visual) or both set (kinematics). |
| script_game_object.cpp:1399, Level.h:387, ai_space_inline.h:25, data_storage_binary_heap_inline.h:96, stalker_movement_manager_smart_cover_loopholes.cpp:252 | UndefReturn (null reference) | by design | Accessors that return `*ptr` and are only called when the object exists. |
| EntityCondition.cpp:435 | CallAndMessage | false positive | `m_object` is set in the constructor; the analyzer took the `who == m_object` comparison as a null hint. |
| CustomRocket.cpp:246 | NullDereference | false positive | `l_pMYU` is the rocket's own geom data, the same pointer `l_this` was taken from. |
| ActorAnimation.cpp:426, :430, :439 | CallAndMessage | theoretical | `g_player_hud` exists whenever the actor is the view entity. |
| PhysicObject.cpp:511, :615 | CallAndMessage / uninitialized.Branch | theoretical | Skeleton shell creation always sets the shell; :615 is the MP net export (State filled when a sync element exists). |
| UIDialogHolder.cpp:51 | CallAndMessage | theoretical | `StartDialog(nullptr)` — no caller passes null. |
| abstract_path_manager_inline.h:123, HelicopterMovementManager.cpp:125, IKLimbsController.cpp:221/:297, space_restriction.cpp:331, space_restriction_composition.cpp:115, stalker_movement_params.cpp:163, stalker_movement_params_inline.h:127, stalker_movement_manager_smart_cover_loopholes.cpp:437, detail_path_manager.h:84, animation_movement_controller.cpp:199, Ik/jtlimits.cxx:224, ui_base.cpp:60 | various | false positive / theoretical | Invariants the analyzer cannot see (evaluator set before use, patrol vertex present, limbs created in Create, composition has >1 restriction, smart cover set while in cover, sort over filled entries, clip input >= 3 points). |
| Ik/IKLimb.cpp:309 | StackAddressEscape | false positive | Collision data keeps a pointer to a local only during the call. |
| Ik/limb.cxx:989 | unix.Stream | debug-only | Debug dump of IK limits. |
| WeaponMagazined.cpp:50–55 | suspicious-enum-usage | intended | Sound-type bit flags OR'ed with the weapon's sound type. |
| stalker_combat_action_base.cpp:250–253 | incorrect-roundings | harmless | `int(x + .5)` for small positive timings. |
| GametaskManager.cpp:181 | pointer-arithmetic-on-polymorphic-object | false positive | Iterator over a vector of objects of exactly that type. |
| HUDCrosshair.cpp:97, searchlight_struct.cpp:35/:195, configs_dump_verifyer.cpp:257 | suspicious-string-compare | intended | `if (strcmp(...))` "differs" tests. |
| fs_registrator_script.cpp:70, :194 | unsafe-functions (asctime) | harmless | Main-thread file time to string for Lua. |
| Actor.cpp:1350 | random-generator-seed | intended | Time-seeded generator. |
| ef_storage_script.cpp:53, :54 | CallAndMessage | script misuse only | Evaluation function called from Lua with nil items. |
