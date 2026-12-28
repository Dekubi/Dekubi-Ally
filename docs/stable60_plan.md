# Stable 60 fps on the target devices: findings and plan (2026-11-17)

## Measured
- **PC used:** Ryzen 5 7500F (6 cores), RTX 5060, 32 GB. Dekubi at commit 483a324, OoT 1.1.1, Zora River save.
- **Frame rate:** about 59 fps on the title screen, **31–35 fps in game at Zora River**. The ROG Ally Z1E and 4 GB VRAM PCs are slower than this PC, so on them the same scene is at or below this.
- **Profile:** 1000 Hz sampling for 16.6 s in game (`EDEN_NX2_SAMPLE_PROFILE`). Report: `docs/profile_2026-11-17_zora_river.txt`.

| Thread | Busy | Notes |
|---|---|---|
| GPU (command thread) | **~86%** | The bottleneck: one thread caps the frame rate |
| CPUCore_0..3 (guest CPU) | ~30% | ~66% of the time in the idle thread |
| VulkanWorker | ~25% | ~74% waiting for work |

On the GPU thread (inclusive; some names are wrong because MSVC folds identical code):
- **Draw: 33%.** Almost all of it is buffer cache page tracking (`WordManager::IteratePages` / `ForEachModifiedRange`, `CheckNativeBankPagesTracked`, `GpuToCpuAddress`, `GetSubmappedRange`). Every draw re-walks the dirty-page bitmaps of the buffers it binds.
- **Compute dispatch: 16%.** KeplerCompute and the OoT network bypass path.
- **Semaphores and the puller: 14%** (`ProcessSemaphoreTriggerMethod`).
- **Command parsing: ~10% self** (DmaPusher, Maxwell3D CallMethod, macro engine).
- **Waiting for the guest: only 14%.** So the GPU thread is about 27 ms of work per 30 ms frame, matching the earlier 27 ms estimate.

## Why the target devices miss 60
- A 60 fps frame needs the GPU command thread under 16.6 ms. It takes about 27 ms on a 7500F, which has faster single-thread performance than the Z1 Extreme.
- More GPU power doesn't help: the RTX 5060 is mostly idle.
- Lower resolution doesn't help either: the work is per draw, not per pixel.

## Plan, biggest win first
1. **Buffer cache tracking per draw (~1/3 of the GPU thread).**
   - Cache "this binding is clean" per buffer and binding, keyed on a global write epoch. Bump the epoch on any CPU write, GPU write or invalidation in the range, and skip `IteratePages` when nothing changed.
   - Also check upstream Eglantine and Lichii for buffer-cache fast paths (Lichii's GPU-thread series #1441/#1585/#1586/#1518/#1520/#1641/#1515/#1516 is already listed in `docs/lichii_port_survey.md`).
   - Expected: GPU thread 27 → ~19 ms.
2. **Split the GPU thread.** Run command parsing (DmaPusher, macros) on one thread and rasterizer work on another (Lichii's split GPU thread; `EDEN_NX2_SPLIT_CHECK` exists for its races). This overlaps the ~10–15% parse cost with draws.
3. **Semaphores (~14%).** Find why the puller's semaphore triggers are expensive (likely a flush or wait per release). Batch them, or make them asynchronous where the guest doesn't read the value back at once.
4. **Compute (~16%).** Profile the OoT network bypass and dispatch path for per-dispatch allocations and descriptor updates.
5. **Then the ROG Ally itself:**
   - Measure on the Ally with `EDEN_NX2_GPU_PROFILE=1`, the 25 W profile and the high-performance plan. 4 guest cores on 8 Zen 4 cores leave room.
   - Pin the GPU thread to a fast core and keep it off the cores the guest uses.
   - Keep VRAM under the device-tier ceiling (Ally 3072 MiB).

Goal check after each step: the same save and spot, `status` frame-time percentiles (p50/p99), and the GPU thread's busy share in a new profile.

## Per target device
Every step above is CPU-side work on one thread, so it helps every device; nothing in it is NVIDIA-only. The device tier (`src/yuzu/device_tier.cpp`) keeps choosing per-device defaults.

- **ROG Ally Z1 Extreme** (8 Zen 4 cores, 780M iGPU, 16 GB shared, 15–30 W).
  - Single-thread speed drops with the power limit, so the GPU-thread work above matters most here.
  - Tier defaults to set:
    - Pin the GPU thread to a fast core, away from the 4 guest cores.
    - Turn off frame dumps and traces.
    - Keep the texture cache ceiling at 3072 MiB, since the iGPU shares RAM bandwidth.
  - Test at 15 W, 25 W and 30 W, on the high-performance power plan (the crash fix from today).
- **4 GB VRAM / 8 GB RAM PCs.**
  - **Memory is a problem now:** the log at Zora River shows a working set of ~10.2 GB (private commit 8.0 GB).
  - On an 8 GB machine that pages, and paging means stutters.
  - Add memory to the plan:
    - Port Lichii's OOM set (#1870/#1963/#1931/#1997).
    - Cap the shader and pipeline caches kept in RAM.
    - Lower the texture cache ceiling (2560 MiB tier).
  - Check by watching `LogMemoryOwners` in the log.
- **AMD, Intel and NVIDIA GPUs.**
  - The GPU itself is mostly idle (RTX 5060), so these mostly differ in driver CPU overhead on the Vulkan worker.
  - Profile the worker once on each (AMD: the Ally, Intel: Arc or an iGPU).
- **AMD and Intel CPUs.**
  - Intel hybrid CPUs (P and E cores): keep the GPU thread and guest cores on P-cores. On Windows that means thread priority and affinity hints; check with `EDEN_NX2_SAMPLE_PROFILE`.

## Order
1. Buffer cache tracking (step 1).
2. Memory working set under ~6 GB for 8 GB PCs.
3. Split GPU thread.
4. Semaphores.
5. Compute.
6. Per-device tier tuning on the Ally.

## Kakariko Village, 28 fps (2026-11-17 22:10, v1.1.4 with the split GPU thread under High accuracy)
**Live profile** (debug server `sample`, 15 s, standing still at night):
- **Front GPU thread:** ~50% waiting for the back (GpuSplit::Backoff 32%, sleeping 18%).
- **Back GPU thread:** ~42% spinning in BackLoop, plus ~13% blocked in RasterizerVulkan::ReleaseFences.
- **The cause is a synchronization stall**, not too much work.

**Front waits for the back, per second** (log, `NoteSiteWait`):

| Wait | Per second | Time lost per second |
|---|---|---|
| **Fence releases** (full drains) | ~1,080 | **~270 ms** |
| **Macro DMA reads** (occlusion reports, macro 0xe2c) | ~38,000 | **~220 ms** |
| GP sync fences | ~760 | ~60 ms |

- **EXP12** (wait only for the writers of the acquired word) is not applied under High GPU accuracy, which delays fences: "1023/s not applied, delayed fences".
- **No gain live:** EXP3=1, EXP12=1 and DMA_SNAPSHOT=1 (all within noise).
- **Slow clears:** ~10/s, each creating a render target (128x128, 1280x720, 2560x1440): a few ms/s of texture cache churn.

**Next tests:**
1. GPU accuracy Normal (F9 live): EXP12 then applies.
2. Occlusion Off (EDEN_NX2_OCCLUSION_OFF=1, at boot): no occlusion reports, so no macro DMA reads and fewer fence acquires; more GPU draws, so check the Ally's iGPU.
3. If Normal helps but breaks visuals: make EXP12 work with delayed fences (wait for the host GPU fence of the release instead of a full drain).

### Kakariko tests, same spot (22:25)
| Setup | fps |
|---|---|
| As shipped (fences Default = delayed under High accuracy) | 27–29 |
| GPU Fence Behavior Immediate | ~30 |
| Immediate + EXP12=1 | ~29 |
| Occlusion Off (+ Immediate) | **13–14** |

- **EXP12 with Immediate fences works** (fence waits 270 → ~170 ms/s), but the time moves to the occlusion DMA reads (~246 ms/s). fps doesn't change.
- **Occlusion Off halves the frame rate.** The game then draws everything, and the back thread (or the GPU) can't keep up. Occlusion culling saves more than its reads cost.
- **Conclusion:** the limit is the back GPU thread's cost per draw (Draw → memory tracker IteratePages ~27%, buffer binds, vertex input), not the waits. The waits only show the front idling while the back works. Next: cut per-draw work on the back.
  - Memory tracker page walks per draw.
  - Small uniform binds.
  - UpdateVertexInput.
  - Slow clears recreating render targets (~10/s).
- **Note:** Dekubi's settings migration (frizti.ini) puts GPU Fence Behavior back to Default at start. A test of it must edit frizti.ini too.

### Gemini's second round, reviewed (22:55)
- **Clears mark only the cleared render target (and depth if cleared): kept.** Right for Maxwell's per-target clears.
- **EXP52 on: kept.** Verify mode: 26,776 lookups, 0 differences. No measurable fps change in Kakariko.
- **FrontDmaReadEarly without its GPU-written guard: reverted to the guard.** Without it, occlusion results could be read before the query cache wrote them.
- **EXP11=1 is now the default:** occlusion reads take the snapshot path. Kakariko, 4 alternating rounds in one session: 25.7 → 28.0 fps (+9%), every round won.
- **Memory:** the working set is steady at ~11.3 GB (no leak); the guest commits ~9.9 GB. An 8 GB PC will page: this needs its own work (goal 3).

## Per-draw cost on the back GPU thread (Kakariko, EDEN_NX2_GPU_PROFILE=1, 23:00)
- **Load:** 27.5 fps; **114,282 draws/s** (~4,150 a frame); back thread busy 833 ms/s. It is now the limit: the occlusion waits are gone.
- **Need:** ~4 µs per draw at 60 fps; now ~7.3 µs.

| Zone | Time per second | Count per second |
|---|---|---|
| other (unzoned) | 220 ms | |
| method | 164 ms | 3.95M methods; 2.31M 3D register writes, 1.19M of them the same value |
| bind stage buffers | 110 ms | 235k (uniforms compared in place: 385k unchanged, 206k changed) |
| update buffers | 78 ms | |
| read handles | 61 ms | |
| fence | 47 ms | |
| split wait | 44 ms | |
| pipeline lookup | 37 ms | |
| fill image views | 36 ms | |
| draw / flush work | 32 ms each | |
| dynamic state | 27 ms | |
| push descriptors | 20 ms | |
| configure | 19 ms | |
| configure draw | 16 ms | |

- **Top methods:** 0x8e4..0x8e6 (constant buffer data, ~940k/s), 0x904/0x914/0x924 (cb binds), 0x586/0x585, 0x5f7/0x5f8.
- **Existing switches, A/B'd live (3 rounds each), none help:**
  - EXP32 texture memo: 29.0 → 27.5, worse; Kakariko misses it.
  - EXP62 batched uploads: 28.2 → 28.2.
  - EXP54 topology class: 28.1 → 28.0.
  - EXP55 vertex key patch: 27.7 → 27.2.
- **EXP11 confirmed safe:** 17.5M snapshot reads, 0 differed.

**Next code changes, in order:**
1. ~~Constant buffer data batching~~: already on (GpuSplit Kind::Method CbBatch, up to 64 words in a row in one write; the method counts are per word).
2. **Bind stage buffers:** skip a uniform bind whose (buffer, offset, size) and content epoch are the same as the previous draw's for that stage. Only 206k of 591k compares found a change.
3. **Read handles:** skip re-reading texture handles when the bound cbuf range is unchanged (per-stage epoch), not the whole memo (EXP32 misses too often here).
4. Measure "other" with EDEN_NX2_RENDER_TRACE / finer zones before touching it.

### Uniform binds measured finer (EDEN_NX2_GPU_PROFILE=2, Kakariko, 31 fps)
- **uniform buffers:** 89 ms/s over 224k binds (0.4 µs each): 368k rebinds, 203k streamed, 107k cached (64 KiB banks), 3.7 GB/s of bound ranges.
- **The in-place compare is a small memcmp:** skipping it saves ~1–2 ms/s and risks stale data. **Dropped** (step 2 above).
- **Native bank check (EXP9=3):** 92k binds/s; "hot" pages compared ~85k/s and changed ~2/s, but those are the per-draw writes no flag sees (the white flashes). Kept.
- **The rest is spread thin:** method 110, other 212, then ~15 zones of 15–46 ms. No single fix halves the per-draw cost.
- **Next (AGENTS.md: port upstream first):** zortos293/Lichii's GPU-thread series #1441, #1585, #1586, #1518, #1520, #1641, #1515, #1516 (docs/lichii_port_survey.md). Port them one at a time, each A/B'd in Kakariko with the zone timers.

### Lichii #1441 (constant buffer writes): checked, not ported (23:20)
- **Built on Lichii's fast-draw delta** (`src/video_core/nx2_fast_draw.h`, "keeps across delta draws"), which Dekubi doesn't have. 7 of its 14 files don't apply.
- **What OoT could use without it:** one translation per constant-buffer selection, and skipping `BufferCache::WriteMemory` on pages no buffer use ever reached.
- **OoT's costs there are small:** cb upload ~18 ms/s, WriteMemory ~2.5% of the back thread. Expected ~3% for a large change.
- **The same holds for the rest of the series:**
  - #1585 (register blocks) and #1641 (reuse draw state) need `IsFastDrawParameter` / `CanReuseDrawState`.
  - #1586 is 18 files.
- **The realistic big step:** port Lichii's fast-draw delta itself (draws that change only a few registers skip most of the per-draw setup). That's the base #1441/#1585/#1641 build on, and where the per-draw time is. It is a multi-session port.
- **Smaller standalone candidates first:**
  - #1518: page protection outside the lock; the back waited on VirtualProtect before draws in Kokiri water.
  - #1515/#1516: report and fence costs. Kakariko spends fence 46 + query report 24 + render enable 8 + counter reset 6 ms/s.

### Lichii #1518 and #1516: tried with a 3-way merge, backed out (23:35)
- **#1518 (page protection after dropping the lock):** merged with 3 small conflicts. It speeds up the locked `OnCPUWrite` path, but in Kakariko that path runs 0 times: "writes 0 locked, 105,420 collected" (Dekubi's EXP35=2 collects every guest write). No gain for OoT, so not kept.
- **#1516 (reports and fences on the back):** its conflicts are built on Lichii's early downloads and read-back pages (`NoteReportPending`, `ReadBackPage`), which Dekubi lacks. Its report-operation part (from #1161) is already in Dekubi's query_cache.h.
- **Conclusion:** Lichii's GPU-thread series isn't portable piece by piece. The per-draw gains sit on two Lichii foundations Dekubi doesn't have:
  - the **fast-draw delta** (#1441, #1585, #1641);
  - **early downloads** (#1516).
- **Porting a foundation is a multi-session project.** Do it in a worktree with Kakariko A/Bs at each step.

### 8 GB RAM: guest memory layout must stay 12 GiB (Gemini's research, 2026-11-18)
- **OoT's actual use:** maps ~7.7 GB at boot and ~8.5 GB in play.
- **The 8 GB layout leaves ~6.5 GB:** SetHeapSize fails and the game aborts.
- **core.cpp forces 12 GiB for Switch 2 titles on purpose** (Lichii issue #1361).
- **Levers left for 8 GB PCs:** host-side only (SEC_RESERVE, TrimZeroPages, texture ceilings, Segment Heap, OOM retry). Reports are in Fritchii-gemini/docs: gemini_memory_layout.md and gemini_lowtier_memory.md.

### v1.1.5 vs v1.1.4, alternating builds at the same game time (2026-11-18)
- **Kakariko:** 1.1.4 28.2, 1.1.5 **33.5** (+19%; 3 rounds, every round won).
- **Kokiri:** 1.1.4 36.9, 1.1.5 35.7 (tie: the rounds flipped, 1.1.5 +6 then −9; the scene swings with time of day).
- **All of 1.1.5's live switches off vs on, same session:** Kokiri 39.0 → 39.6, Kakariko 32.9 → 33.6. The new code doesn't slow anything.
- **Fast-draw delta:** 0 delta draws in OoT even after EXP64/65/66 (every draw changes shader or handle data). The gain comes from #858's always-on skips, #2037 and the rest.
- **Lesson:** benchmarks of separate launches drift with game time (Kakariko 47 → 33 fps with no build change). Compare builds only alternately.
