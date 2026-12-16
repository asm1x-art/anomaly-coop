# Static analysis: xrRender_R4 with Layers/xrRender, xrRenderDX10 (2026-12-16)

clang-tidy 22, 230 files of the R4 project (`run.sh xrRender_R4`); the shared `Layers/xrRender` and `xrRenderDX10`
sources are covered through it. R1/R2/R3 not run separately (they mostly compile the same shared files).
Filtered as noise: bugprone-throwing-static-initialization, bugprone-unchecked-string-to-number-conversion.

Files owned by other branches right now: engine-mt-render (FTreeVisual, HOM, ParticleEffect, ResourceManager_Resources,
r__dsgraph_build, xrRender_console, r4.cpp/.h), engine-null-render / engine-crash-reports (dx10HW, dx10Texture, r4.cpp,
NullD3D/*). Nothing was reported in them except r4_loader.cpp (below).

| Where | Check | Verdict | Notes |
|---|---|---|---|
| Layers/xrRenderDX10/dx10DetailManager_VS.cpp:305 | CallAndMessage | **bug, fixed** | Grass/detail instancing writes the instance matrices through `c_storage`, mapped from the vertex-shader constant `array`. `get_ConstantDirect` returns null when the pass's shader has no such constant (a shader mod that does not match), and the code wrote through null (only a VERIFY, empty in release). The grass-bender arrays next to it were already checked. Now such a pass is skipped. |
| Layers/xrRender/ModelPool.cpp:140, :157 | CallAndMessage (uninitialised `H.type`) | **bug, fixed** | `r_chunk_safe(OGF_HEADER)` result ignored: a model without a header chunk created a visual of a random type (or "Unknown visual type" with no file name). Now a fatal error naming the model. |
| Layers/xrRenderPC_R4/r4_loader.cpp:308 | CallAndMessage | bug, отложено: ветки engine-mt-render / engine-null-render / engine-crash-reports | Same ignored OGF header in level visuals (R1/R2/R3 loaders have the same code). Fix together after those branches are merged. |
| Layers/xrRenderDX10/dx10ConstantBuffer_impl.h:30, :36, :43 | CallAndMessage (uninitialised matrix) | false positive | From SkeletonX.cpp:157: `p_WVP` is set whenever `g_taa.mv` is on (same flag checked at :67); the analyzer assumes the global can change in between. |
| Layers/xrRender/FSkinned.cpp:829, :842, :857, :874 | NullDereference | theoretical | `_CollectBoneFaces` with a model that has no CPU index copy (`m_Indices`); all skinned OGFs carry indices. |
| Layers/xrRender/ETextureParams.h:132 | cplusplus.PlacementNew | false positive | Placement-new of a `shared_str` member inside its own struct: alignment is that of the member. |
| Layers/xrRenderDX10/dx10ConstantBuffer.cpp:68 | suspicious-string-compare | intended | `if (memcmp(...)) return false;` |
| Layers/xrRender/TextureDescrManager.cpp:131 | suspicious-string-compare | intended | `stricmp(a) && stricmp(b)` — "none of" test. |
| Layers/xrRenderDX10/dx10r_constants.cpp:385, 3DFluid/dx103DFluidObstacles.cpp:319 | too-small-loop-variable | harmless | u16 counters over constant-buffer and geometry counts that are far below 65536. |
| Layers/xrRender/D3DUtils.cpp:304 | float-loop-counter | harmless | Debug drawing (circle segments). |
| Layers/xrRender/dxRenderDeviceRender.cpp:161, :162, :259, :260; ParticleEffectDef.h:47; 3DFluid/dx103DFluidGrid.cpp:168 | integer-division | intended | Half screen size in pixels, atlas frame row, grid cell index. |
| xrCore/_bitwise.h:89/:110 via r4_rendertarget_phase_PP.cpp:133, DetailManager_VS.cpp:37 | BitwiseShift | see findings-xrCore.md | iFloor/iCeil. |
