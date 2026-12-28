# Frizti/Fritchii port survey (2026-11-17)

Scope: all branches of Frizti/Fritchii (nx2, hotfix/v4.1, oot-gather-fix, test/no-sky-fold), commits since 2026-10-20, 15 releases (v4 to v5.8.4, last 2026-11-11), 73 PRs.

## Key finding

Dekubi is already at Fritchii v5.8.3/v5.8.4 level. Evidence by identifier: EXP35, 39, 42, 43, 48-63, EDEN_NX2_PRECOMPILE, PRECOMPILED_FAST, CANONICAL_KEYS, ASYNC_TRANSLATE, ASYNC_DISCARD, RENDER_CLOCK, TC_COLD_FRAMES, JIT_WARM, JIT_FAST_COMPILE, READ_THROTTLE, ZERO_TRIM, AMD_APP_CACHE, IR_POOL_CAP, SEC_RESERVE, the hitch log (nx2_hitch.cpp), Nx2ShaderStamp.cmake, evicted_pointer_slots (Lichii #1143), compute rebuild `pending` / MaxComputeRebuilds (Lichii #969), DLSS quality, mesh-shader fallback, colour write mask (Fritchii #29 / Lichii #353), relocation guard by address (b3396c01), NO_COOP_MATRIX, NO_MAX_RES. EXP47 is absent on purpose (Fritchii reverted it in v5.8.4, 4f5c5314).

No public Fritchii branch has a commit newer than 2026-11-11 02:08 (v5.8.4). The unreleased v6 is not public. So nothing is left to port from Fritchii's own history; everything worth porting is in open PRs by outside contributors (never merged by Frizti, so in no release). All PRs below are OPEN.

Counts: 0 unported commits on Fritchii branches; 15 open PRs relevant (3 P1, 5 P2, 7 P3 or skip); about 20 further PRs are irrelevant (docs, UI, Linux packaging, Nix, DLSS-G, zh_CN, closed duplicates).

## Top 10 to port first

1. PR #72 commit 065e04e8: skip unbuilt pipelines into targets redrawn every frame (OoT shader-build stutter in Hyrule Field and on new enemies; EDEN_NX2_ASYNC_REDRAWN).
2. PR #62 (d2985bf1, 58ca824b): held draws claim their own build, 16 ms wait cap, worker priority boost (area-load bursts; held time 8.8 s to 5.5 ms in Hyrule Field).
3. PR #35 23b88f1c: fast-path DMA reads on pages not written by the GPU (front-thread cost; GPU command thread ~27 ms in Castle Town).
4. PR #72 256577ca: query cache probes small report ranges in dense pages (Lichii #1515).
5. PR #72 5136f292: invalidate deleted buffer bindings across channels (Lichii #1459; stale storage bindings).
6. PR #72 c5fcd6e6: bound graphics prebuild to the cache budget, recent-session records first (Lichii #1334).
7. PR #55 dbe9967d: defaults for GPUs under 5 GiB VRAM (OoT 19.6 to 30 fps on a GTX 1650).
8. PR #61 862676d3: allow AMD drivers to overallocate device memory (AMD 8 GB allocation failures).
9. PR #57 378dfc34: window stuck on "Closing software..." after a long session.
10. PR #34 6a80cfda: evict unused transient render targets under memory pressure (gated on g_nx2_ampere as written).

## Table (sorted by priority)

| Pri | Commit / PR | Title | Why it matters for Dekubi | In Dekubi? | Files | Port difficulty |
|---|---|---|---|---|---|---|
| P1 | 065e04e8 (PR #72, based on oot-gather-fix, Nov 2026) | vk_pipeline_cache: skip unbuilt pipelines into targets redrawn every frame | OoT scene colour target counts as Persistent, so every new object or effect waits for its pipeline; this is the hitch class behind area-load and first-hit stalls | No: `ASYNC_REDRAWN` absent (async_draw_policy.cpp test exists without it) | vk_pipeline_cache.cpp, pipeline_cache_policy.h, image_base.h, texture_cache.h/_base.h, types.h, tests | Medium (touches texture cache image state; reporter on RX 9060 XT saw the stutter gone) |
| P1 | d2985bf1, 58ca824b, 67512c4b (PR #62) | Vulkan: fewer shader-build hitches (claim held builds, wait cap, boost workers) | Targets multi-second to 1 s holds while pipelines compile after loads; merges cleanly with #72 | No: `CLAIM_HELD_BUILDS`, `WAIT_LIMIT_MS` absent | pipeline_build.h, vk_graphics_pipeline.cpp, common/thread.cpp/.h, main.cpp | Medium; skip the Linux NVIDIA cache commit; overlaps #72 in pipeline_build.h |
| P1 | 23b88f1c (PR #35) | Fast-path DMA reads on pages not written by the GPU | Cuts drain/flush on front-thread DMA reads; plausible gain for the 27 ms GPU command thread. Author did not verify occlusion correctness | No | engines/maxwell_3d.cpp (+48/-12) | Medium-high (report-write correctness; A/B with PB_CHECK and flash watch) |
| P2 | 256577ca (PR #72) | query_cache: probe small report ranges in dense pages | Lichii #1515 adaptation; query lookups scale with entries per page | No | query_cache_base.h | Low |
| P2 | 5136f292 (PR #72) | buffer_cache: invalidate deleted buffer bindings across channels | Lichii #1459 / Eglantine c6d2acd37a; stale bindings can give wrong or flickering data | No: deleted_buffer_bindings.h absent | buffer_cache.h, deleted_buffer_bindings.h, test | Low |
| P2 | c5fcd6e6 (PR #72) | vulkan: bound graphics pipeline prebuild to the cache budget | Boot and background prebuild share one budget; helps RAM on 8 GB PCs and boot stalls | No | vk_pipeline_cache.cpp/.h | Medium |
| P2 | dbe9967d (PR #55) | video_core: defaults for GPUs with less than 5 GiB VRAM | OoT median 19.6 to 30 fps on GTX 1650; check it does not clash with our ROG Ally texture cache ceiling | No: host_video_memory.* absent | host_video_memory.cpp/.h, patch_manager.cpp, vk_texture_cache.*, texture_cache.h | Medium |
| P2 | 862676d3 (PR #61) | vulkan: allow supported AMD drivers to overallocate device memory | 27 upstream failing sessions on AMD 8 GB cards in OoT; relevant to RDNA3 iGPU shared heap | No | vulkan_device.cpp | Low |
| P2 | 378dfc34 (PR #57) | Fix "Closing software..." hang after stopping a game | Hang after a 27 min OoT session, needs Task Manager | No | core.cpp, main_window.cpp/.h | Low-medium |
| P3 | 6a80cfda (PR #34) | Evict unused transient render targets under memory pressure | RAM/VRAM relief; gated on `g_nx2_ampere`, needs un-gating and an A/B on AMD | No | texture_cache.h/_base.h, image_base.h | Medium |
| P3 | 3f31d4da (PR #51) | shader: recognize IMAD (0x224) GPR writes in return-link analysis | Only matters if a log shows "native call linkage mode" rejections (Lichii #1008 piece) | No | native lowering | Low |
| P3 | e8469a54 (PR #64) | log: per-second FPS, frame times, run summary with 1% lows | Fits the lows goal; log-based 1% / 0.1% lows with no extra tools | No (Dekubi has its own perf graph) | PerfStats | Low |
| P3 | 08be6cdf (PR #52) | vulkan: refresh blend attachments in place (black menus on Linux GCC) | Only Linux GCC builds; Dekubi ships a GCC-built AppImage, so check for black blended draws | No | vk_graphics_pipeline, rasterizer | Low |
| P3 | 41f860bf, 35b99bfe (PR #60) | audio: no-microphone input device | Keeps Bluetooth headsets in A2DP; Dekubi has the Switch 2 mic fix (5ee1a7a0) but no "none" option | Partial | audio_core input, settings | Low |
| P3 | fd52bd5d and 4 more (PR #73) | vulkan: opt-in frameskip | Drops frames instead of slow motion; not a goal here | No | rasterizer | Medium; skip |

Already in Dekubi or not relevant (no action): PR #33 (compute rebuild pending; Dekubi has the Lichii #969 version), #29 (colour mask), #30 (ParamPackage, 1521079e), #31 (mic), #20 (NUP metadata), #59 (NX format), #19/#25 (Linux build), #36 (controls UI), #23/#56/#65/#38 (frame generation, DLSS-G), #66 (Nix), #67-#71 (docs, typos), #46 (zh_CN), #47 (Fire Emblem).

## Open Dekubi problems

- **Zora River 6 s freeze** (recipe entry missed on a storage-buffer pointer answer, then a 5.9 s driver compile): Fritchii's relevant fixes are already in Dekubi: c0fa5c09 (evicted pipelines keep storage buffer pointers, Lichii #1143) and f253d02a (dispatch keeps the old pipeline while a rebuild compiles, Lichii #969). No public Fritchii commit goes further. PR #62 and #72 only concern graphics draws, not compute dispatch waits, so this needs our own fix: a compute pipeline whose key missed the recipe should build off-thread and be skipped or retried, not waited on.
- **Area-load stalls up to ~1 s**: PR #72 (065e04e8) and PR #62 are the two candidates; both target draws held on unbuilt pipelines.
- **GPU command thread ~27 ms in Castle Town / Hyrule Field**: candidates PR #35 (DMA read fast path) and PR #72 256577ca (query probing). Fritchii's critical-path tooling (tools/nx2/critical_path.py, EDEN_NX2_TIMELINE) is already in Dekubi.
- **OoT text glitch (Lichii #1310, Gold Skulltula box)**: Fritchii's b3396c01 (relocation guard by address, "garbled dialogue text", v5.1) is already in Dekubi; Fritchii has no other fix. Fritchii v5.1 reverted the Lichii #820 and #700 accumulator ports (white fog and glowing geometry in Hyrule Field); do not port those again.
