# Static analysis: xrPhysics (2026-12-16)

clang-tidy 22, 59 files (`run.sh xrPhysics`). Filtered as noise: bugprone-throwing-static-initialization (5).
Before failed asserts were marked noreturn, two more reports came from code after `R_ASSERT2(false, …)`
(PHJoint.cpp:1553 slider/unknown joint anchor): unreachable in practice, gone with the annotation.

| Where | Check | Verdict | Notes |
|---|---|---|---|
| xrPhysics/PHSimpleCharacter.cpp:60 (test_sides) | UndefinedBinaryOperatorResult | **bug, fixed** | `dist = norm·center - tri.dist`, but `CalculateInitTriangle` sets only `tri.pos` (plane offset); `tri.dist` is uninitialised stack memory (only DEBUG builds set it, to -inf). Intended value is the distance of the box centre from the triangle plane: `norm·center - tri.pos` (the same formula `CalculateTriangle` uses). Used by `ValidateWalkOnMesh`: whether the character may climb/step onto the obstacle in front. File also touched by engine-ids32 (far lines, merges cleanly). Needs an in-game check. |
| xrPhysics/collisiondamagereceiver.cpp:36 | CallAndMessage | possible, not fixed | `o_damager->BonceDamagerCallback` when the damager has a character ph_object but no ref object; characters always have one. File belongs to engine-ids32 (отложено: ветка engine-ids32 if a guard is wanted). |
| xrPhysics/PhysicsShell.h:378 | virtual-near-miss | intended | `setMass1` is a separate method (mass without density recompute), not a misspelt override. |
| xrCore/_quaternion.h:368 via matrix_utils.h | UndefinedBinaryOperatorResult | false positive | see findings-xrCore.md. |
| xrCore/_bitwise.h:89/:110 via PHAICharacter.cpp:57, PHWorld.cpp:502 | BitwiseShift | see findings-xrCore.md | iFloor/iCeil. |
