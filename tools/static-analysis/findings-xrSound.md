# Static analysis: xrSound, xrParticles (2026-12-16)

clang-tidy 22: xrSound 20 files, xrParticles 8 files. Filtered as noise: bugprone-throwing-static-initialization (4 + 2).
Before failed asserts were marked noreturn, two more reports came from code after `R_ASSERT(E)` in
SoundRender_Core_StartStop.cpp (i_stop/i_rewind): gone with the annotation.

| Where | Check | Verdict | Notes |
|---|---|---|---|
| xrSound/SoundRender_Core_StartStop.cpp:28 (i_start) | CallAndMessage | theoretical, not fixed | With zero sound targets `T` stays null. `i_start` is reached only after `i_allow_play` found a target, and the core does not update emitters without a device. |
| xrParticles/particle_effect.h:68 | undefined-memory-manipulation | harmless | `CopyMemory` of `Particle` (plain vectors with constructors). |
| xrParticles/noise.cpp:53 | random-generator-seed | intended | Fixed seed for the Perlin table, so noise is the same every run. |
| xrCore/_bitwise.h:89 | BitwiseShift | see findings-xrCore.md | |
