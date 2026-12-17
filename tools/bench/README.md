# Bench suite (PC measurements without a person at the PC)

Numbers for the engine decisions that wait for "a PC measurement": FPS and frame times per place and setting, engine
marks (tree/detail draw calls, culling, particles), the Lua profile in combat and in a camp, memory at texture_lod 0
and 2, loading with and without `-cdb_cache`, iFloor/iCeil against floorf/ceilf, screenshots for visual verdicts.

## Parts

| file | what |
|---|---|
| `run-bench.ps1` | Windows runner, the one entry point on the PC |
| `../../gamedata/scripts/bench_run.script` | the suite inside the game (`-bench <suite>`), steps from `mod_system_bench.ltx` |
| `../../gamedata/configs/mod_system_bench.ltx` | places, routes, settings sets, suites (`full`, `quick`, `loadmem`, `smoke`, `hitches`, `hitches_smoke`, `lights`, `lights_smoke`) |
| `report.py` | Markdown report of a run, or of a run against an older one (`--vs`) |
| `run_stand.sh` | the suite on the dev server under Wine with `-null_render` (checks the suite, not the numbers) |
| `save/bench_esc.*` | the Cordon save every run starts from |

Engine side (console, off unless called): `prof_stats <s> <label> [frames]` writes its summary also as a JSON line
(`frames`: frame times only, no per-mark cost), with 1% / 0.1% lows and spike counts; `bench_mem <label>` (private
bytes, working set, free commit); `bench_ifloor <label>`; `bench_shot <label>`. All lines go to
`$app_data_root$\bench_results.jsonl`. New prof_stats mark: `detail draw` (grass draw calls, next to `tree draw`).

Lighting (suite `lights`): marks for every lighting stage (`Render_scene: gbuffer`, `sun`,
`render_lights: shadow maps`, `accum ...`, `R_occlusion::occq_get: wait`), counters as calls per frame (`count: omni
part shadow`, `count: spot shadow`, `count: occlusion query`, `count: occluded`), and with `r__gpu_prof 1` the GPU time
of the same stages as `gpu: <stage>` marks (only while `prof_stats` runs with marks). A suite may name its own base set
(`base_set` in its section); the `hour, N` step holds another time of day.

## Running on the PC

Only when nobody plays: the runner refuses to start while any Anomaly game runs. Use a TEST COPY of the game with the
build to measure in its `bin` (or pass `-Exe`; the copy's exe is put back afterwards). The copy's own appdata, saves
and settings are not touched: the bench uses `appdata_bench` and `fsgame_bench.ltx` in the copy.

    powershell -ExecutionPolicy Bypass -File tools\bench\run-bench.ps1 -Game H:\anomaly-bench -Suite full -Out X:\coop\bench

Options: `-Exe <path>` (the exe to measure), `-Tag <name>`, `-Parts main,load_nocache_1,...`, `-Monitor 2`,
`-Width/-Height` (default: the monitor's size), `-MinFreeCommitGB 11`, `-NoReport`.

- `full`: main suite (~55-60 min) + loading/memory parts (5 x ~3 min) = about 75 min.
- `quick`: base against all new options, one repeat (~20 min) + 2 loading parts = about 25 min.
- `smoke`: every action once (~8 min), to see that the suite works with a new build.
- `hitches`: long frames with their cause (`prof_spikes 33`): Cordon/Garbage/Bar walks through the smart terrains, inventory/PDA, a save, a fight, level changes; walks with and without `spawn_budget_ms 8` (~40 min). `hitches_smoke`: its Cordon part (~12 min). `-Hitches <ms>` adds the hitch list to any suite.
- `lights`: what lighting costs: A/B sets at the Cordon village and the Bar, noon and night, marks and GPU time per stage, screenshots (~40 min). `lights_smoke`: every lights step once, short.

The window goes to the second monitor (SetWindowPos with SWP_ASYNCWINDOWPOS, never activated); no cursor or keyboard
input. Results: `<Out>\<Tag>\{meta.json, main\, load_nocache_1\, ...}` with `xray.log`, `bench_results.jsonl`,
`bench_status.txt`, `mem_samples.csv` (every 5 s), `shots\`; `report.md` if Python is installed.

Old against new: run the suite once per build (same game copy, same settings, same resolution), then

    python tools/bench/report.py X:\coop\bench\<new tag> --vs X:\coop\bench\<old tag> -o report.md

## How a measurement works

The actor is put at a place (a smart terrain plus offsets, points off the AI grid dropped), the settings set is
applied (`[bench_sets]`, on top of `base`), 3 s settle, then `prof_stats <s> <label> frames` times every frame while the
actor is carried along the route at a fixed speed (small teleports per frame, facing the way) or turned 360 degrees on
the spot. Repeats interleave the sets (A B C A B C), so slow drift in the world (NPCs walking in, time of day) hits all
of them. Time is held near 12:00 and the weather at `w_clear1`; emissions are blocked unless the suite starts one; the
actor takes no hits (`actor_on_before_hit`) and is healed every frame (no `g_god` in this build). The combat scene
spawns `bandit_sim_squad_advanced` and `army_sim_squad_advanced` 35 m away as enemies with the actor as their target.

Single player, no co-op server: the bench is about the engine, and the co-op world's time and weather come from the
server, which would not hold still.

## Server check

    tools/bench/run_stand.sh _build/linux/bin/AnomalyDX11.exe smoke

Under Wine with `-null_render` the frame times are meaningless (no video card, no draw calls); the run only shows that
every step works and that the results and the report come out.
