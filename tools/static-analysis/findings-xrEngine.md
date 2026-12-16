# Static analysis: xrEngine (2026-12-16)

clang-tidy 22, 106 files (`run.sh xrEngine`). Filtered as noise: bugprone-throwing-static-initialization (41),
bugprone-unchecked-string-to-number-conversion (22).

| Where | Check | Verdict | Notes |
|---|---|---|---|
| xrEngine/xr_ioc_cmd.cpp:778 (CCC_r2::Status) | NullDereference | **bug, fixed** | When the renderer list did not exist yet, Status created it but kept `tokens == nullptr` and dereferenced it. It also walked the member `tokens` to the list end, so later base-class uses (tips, info) saw an empty list until the next Execute/Save. Now the list is created first and a local pointer is walked. |
| xrEngine/Device_wndproc.cpp:94 | uninitialized.UndefReturn | **bug, fixed** | `WM_SYSKEYDOWN` returned "handled" without setting `result`, so WndProc returned stack garbage as the LRESULT. Now 0 (what Windows expects for a handled WM_SYSKEYDOWN). |
| xrEngine/IGame_Level.cpp:107 | UndefinedBinaryOperatorResult | **bug, fixed** | `r_chunk_safe` leaves `hdrLEVEL H` untouched when the level has no header chunk; the version check then compared garbage. `H` is zero-initialised, so such a level fails the check with its message. |
| xrEngine/xrImage_Resampler.cpp:330, :369, :458, :494 | CallAndMessage | false positive | Null filter only for an unknown filter id (switch default); all callers pass a valid id. |
| xrEngine/x_ray.cpp:125 | suspicious-string-compare | intended | `if (_stricmp(...)) continue;` — correct use. File belongs to engine-crash-reports/engine-null-render anyway. |
| xrEngine/GameFont.cpp:292, :302 | integer-division | intended | Glyph row index `i / cpl`. |
| xrEngine/line_edit_control.cpp:98 | nondeterministic-pointer-iteration-order | intended | Sort + unique of pointers only to delete each action once. |
| xrEngine/shader_bus.cpp:1052 | suspicious-memory-comparison | intended | Bitwise compare on purpose (comment: uint values that read as NaN). |
