# Static analysis: xrGame/ui (2026-12-16)

clang-tidy 22, all 168 files of `src/xrGame/ui` (`run.sh xrGame '/xrGame/ui/'`).
Filtered as noise: bugprone-throwing-static-initialization, bugprone-unchecked-string-to-number-conversion.
Files owned by engine-ids32 (UIActorMenu.h, UIActorMenuInventory.cpp, UIActorMenuDeadBodySearch.cpp, UICharacterInfo,
UIMap*, UIMapWnd*): nothing real reported in them.

| Where | Check | Verdict | Notes |
|---|---|---|---|
| ui/UIActorMenu_action.cpp:378 (OnItemFocusLost) | NullDereference | **bug, fixed** | The function checks `itm` for null, then reads `itm->m_pData` for the Lua callback `actor_menu_inventory.CUIActorMenu_OnItemFocusLost` without the check. `itm` comes from `smart_cast<CUICellItem*>` in CUIDragDropListEx and is null when the window is not a cell. |
| ui/UIActorMenu_action.cpp:399 (OnItemFocusedUpdate) | CallAndMessage | **bug, fixed** | Same: `itm->FocusReceiveTime()` after an `if (itm)` block. Returns early on null now. |
| ui/UIAnimatedStatic.cpp:63 | DivideZero | **bug, fixed** | `oneFrameDuration` is a function-level `static` starting at 0; an animated static that plays before its frame count is set (or with 0 frames) divides by zero (integer: crash). Guarded. Note: the static is shared by all animated statics, so two of them with different timings use the last computed duration — pre-existing, left as is (would change UI animation). |
| ui/UITalkWnd.cpp:61 (InitTalkDialog) | CallAndMessage | **bug, fixed** | `if (m_pActor && !m_pActor->IsTalking()) return;` then `m_pActor->GetTalkPartner()`: with no actor (loading, death) it dereferenced null. Now returns when there is no actor. |
| ui/UIMainIngameWnd.cpp:206 | suspicious-missing-comma | **bug, fixed (no effect)** | `"invincible" "artefact"` concatenated into one string; the array is declared [7]. The loop reads only the first five names, so nothing changed at run time; comma added. |
| ui/UIItemInfo.cpp:247, :254, :291, :338, :343, :377 | CallAndMessage / NonNullParamChecker | false positive | `pInvItem == m_pInvItem`, checked right before; the analyzer assumes `Enable()` (virtual) may change the member. |
| ui/UIInventoryUpgradeWnd.cpp:145 | CallAndMessage | theoretical | `m_item` is created in Init and used without a check in both branches above. |
| ui/UIMMShniaga.cpp:178 | NonNullParamChecker | false positive | Switch covers every page id. |
| ui/UIDragDropListEx.cpp:855 | unused-return-value | harmless | `std::unique` result not used (no erase), but the cells of a rect are all different anyway: a no-op. |
| ui/UIActorMenu.cpp:572, UIActorMenuInventory.cpp:1957, UIDragDropReferenceList.cpp:128, UIRankingWnd.cpp:96/:235, UITabControl.cpp:192, UIWpnParams.cpp:255 | too-small-loop-variable (u8) | harmless | Belt cells, stats, tabs, ammo types: always far below 256. |
| ui/UIActorMenuTrade.cpp:70, :73 | too-small-loop-variable (u16) | harmless | Items in a trade list, below 65536. |
| ui/UIDragDropListEx.cpp:922, :923 | integer-division | intended | Cell grid centre in whole cells. |
| ui/UIKickPlayer.cpp:175, UIMainIngameWnd.cpp:418 | suspicious-string-compare | intended | `if (stricmp(...))` "differs" tests. |
| ui/UICheckButton.h:44, UIBtnHint.h:18 | virtual-near-miss | intended | `InitTexture2`, `Draw_` are separate helpers. |
| ui/* 16× | parent-virtual-call | intended | UI classes calling a grandparent on purpose (skip the parent's handling); MSVC/X-Ray idiom. |
| xrServerEntities/PropertiesListTypes.h:825 | string-constructor | bug in editor-only code, отложено: ветка engine-ids32 (xrServerEntities) | `return 0` as `xr_string` (null → std::string is UB) when a token value is unknown; only the level-editor property lists use it. |
