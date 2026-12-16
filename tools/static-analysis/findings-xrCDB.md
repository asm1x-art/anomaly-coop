# Static analysis: xrCDB (2026-12-16)

clang-tidy 22, 39 files (`run.sh xrCDB`). Filtered as noise: bugprone-throwing-static-initialization (3).

| Where | Check | Verdict | Notes |
|---|---|---|---|
| xrCDB/Frustum.cpp:345 (ClipPoly) | uninitialized.Assign | false positive | Needs an empty input polygon; the loop returns 0 as soon as a clipped polygon has < 3 points, and callers pass >= 3 (VERIFY in CreateFromClipPoly). |
| xrCDB/ISpatial_q_ray.cpp:287 → _vector3d.h:524 | UndefinedBinaryOperatorResult | false positive | `isect_fpu`: a coordinate inside the slab keeps MaxT = -1, so it can only be the chosen plane when all MaxT < 0, and that returns false before coord is used. |
| xrCDB/OPC_PlanesCollider.cpp:165 | undefined-memory-manipulation | harmless | `CopyMemory` of OPCODE `Plane` (user constructors only, plain floats). |
| xrCDB/xrCDB.cpp:197 | undefined-memory-manipulation | harmless | Same for `AABBNoLeafNode` (tree load). |
| xrCore/_bitwise.h:89 via xrCDB_Collector.cpp:358 | BitwiseShift | see findings-xrCore.md | iFloor. |
