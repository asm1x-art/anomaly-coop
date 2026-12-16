# Static analysis round 2: xrRender_R1, R2, R3 own sources (2026-12-16)

clang-tidy 22 over the files that belong to each renderer only (`Layers/xrRenderPC_R1` 20, `_R2` 59, `_R3` 65); the shared
`Layers/xrRender` and `xrRenderDX10` were covered with R4 in round 1 (findings-xrRender.md).

| Where | Check | Verdict | Notes |
|---|---|---|---|
| xrRenderPC_R1/FStaticRender_Loader.cpp:268, R2/r2_loader.cpp:289, R3/r3_loader.cpp:307, R4/r4_loader.cpp:307 (LoadVisuals) — round 1 deferred | CallAndMessage (uninitialised `H.type`) | **bug, fixed** | The OGF header of each level visual was read with `r_chunk_safe` and the result ignored: a visual without the chunk got the previous visual's type (or garbage for the first). Now a fatal error naming the visual's index. |
| xrRenderPC_R2/light_GI.cpp:35 | UndefinedBinaryOperatorResult | theoretical | `dir` unset for light types other than point/spot/omni-part; GI is computed only for those. |
| R1 FStaticRender_RenderTarget.cpp:54/:129 and others → _bitwise.h | BitwiseShift | see findings-xrCore.md | iFloor/iCeil. |
