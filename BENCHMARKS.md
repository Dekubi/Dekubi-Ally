# Direct NVN Benchmarks — Dekubi Ally

> **Scope:** section 1 is a synthetic test. Section 2 compares both renderers in the game at one spot. Outdoor Castle Town is not measured yet.

---

## 1. Synthetic Isolated Proof Microbenchmark (`direct_nvn_tests.exe`)
- **Workload:** 50 consecutive frames × 4 draws/frame = **200 total draws** (direct triangle + indexed checkerboard textured quad + depth-occluded triangle + alpha-blended quad, 64×64 RGBA8 + D32F) submitted through real `Dynarmic::A64::Jit` ARM64 calls -> `GuestAbiDispatcher` -> `DirectNvnRuntime` -> real headless `Vulkan::Device` + `nvnQueueFinish`.
- **Pipeline state:** Warm cache after frame 1 (`pipelines_created = 2`, `pipeline_cache_hits = 202`, 0 recompilations across frames 2–50).

| Configuration | Total (50 frames / 200 draws) | Avg / Frame | Avg / Draw | Pipelines Created | Cache Hits |
|---|---:|---:|---:|---:|---:|
| **Direct NVN (Phase 4, single-threaded)** | `1,428.6 µs` | `28.57 µs` | `7.14 µs` | `2` | `202` |
| **Direct NVN (Phase 4b, mutex + chained pools + MRT)** | `1,907.4 µs` | `38.15 µs` | `9.54 µs` | `2` | `202` |
| **Direct NVN (Phase 4b + `VK_LAYER_KHRONOS_validation`)** | `1,995.6 µs` | `39.91 µs` | `9.98 µs` | `2` | `202` |

*Note: These figures include per-submission `vkAllocateCommandBuffers`, per-draw `vkAllocateDescriptorSets` + `vkUpdateDescriptorSets`, `vkCreateFramebuffer`, `vkQueueSubmit`, and full GPU fence drain (`nvnQueueFinish`). Further CPU reduction is expected in Phase 5/6 by pooling framebuffers, reusing command buffers/descriptor sets via `Vulkan::Scheduler` / `ResourcePool`, and batching submits.*

---

## 2. Commercial Game A/B Benchmarks (LLE Fallback vs. Direct NVN)
### Latest: `101b58d44`, two runs each, alternating
Same build (plus one temporary log line for each frame), same save and spot as below: "Hookshot Get", standing in the Kakariko doorway,
RTX 5060 8 GB, last 30 s of each run. A low is the average of the slowest 1% or 0.1% of frames.

| Renderer | FPS | 1% low | 0.1% low | P50 | P95 | P99 | Longest | GPU load | RAM (private) | Video memory |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Default (LLE), run 1 | 67.7 | 44.9 | 37.2 | 14.5 ms | 18.6 ms | 20.9 ms | 29.1 ms | 48% | 7.1 GB | 4.9 GB |
| Default (LLE), run 2 | 63.0 | 38.2 | 28.4 | 15.6 ms | 20.4 ms | 22.6 ms | 35.7 ms | 47% | 7.0 GB | 4.9 GB |
| Direct NVN, run 1 | 27.3 | 17.7 | 15.6 | 36.0 ms | 45.8 ms | 52.8 ms | 63.9 ms | 32% | 8.8 GB | 6.3 GB |
| Direct NVN, run 2 | 26.5 | 17.8 | 16.1 | 36.9 ms | 48.0 ms | 53.5 ms | 61.9 ms | 29% | 8.8 GB | 6.3 GB |

**Direct NVN is still about 2.4 times slower and uses more memory, so the default renderer stays the default.** It keeps the GPU less
busy, so the time is lost on the CPU. The 0.1% lows rest on 1 or 2 frames per run.

### First comparison
Ocarina of Time (Switch 2), 2026-12-29, RTX 5060 8 GB, commit `0c7c320fb`, save "Hookshot Get", Link standing still in the
Kakariko Village doorway. Rates are from the presenter's 10-second reports, the last 50 to 60 s of each run.

| Renderer | Average FPS | Mean frame | Longest frame | GPU load | RAM (private) | Video memory |
|---|---:|---:|---:|---:|---:|---:|
| Default (LLE) | 70 | 14.3 ms | 23 ms | 54% | 7.3 GB | 5.2 GB |
| Direct NVN | 12 | 81.8 ms | 353 ms | 66% | 12.5 GB | 7.5 GB |

**At `0c7c320fb`, Direct NVN was about 6 times slower here and uses more memory. The default renderer stays the default.**

- The doorway looks the same in both renderers by eye, from screenshots of separate runs. No pixel comparison was made.
- Host pacing was on for Direct NVN and off for the default renderer; it held no frames in the Direct NVN runs checked.
- Direct NVN took no screenshot in its own benchmark run (the debug server does not see its frames). The spot is known from
  runs with the same save and the same button presses.
- Removing the GPU wait on every present (`0c7c320fb`) took Kakariko from about 10 to mostly 12 to 14 FPS while walking.
- Not comparing large unchanged buffers (`2444d49de`): same spot, two runs, last 50 s of each: 14 FPS, mean 70 to 71 ms
  (81.8 before), longest frame 396 and 427 ms. Memory use did not change. Still about 5 times slower than the default
  renderer. The second run also had a small report copy that was removed before the commit.
- Memory pools in video memory instead of system memory (`d708bf3fa`): same spot, two runs, last 40 s of each: about 16 FPS, mean 62
  and 64 ms (reports from 57 to 78 ms). Two runs of slightly different builds gave 18 FPS, 55 and 56 ms. Other programs were using
  the GPU, so single runs vary. GPU timestamps: 55 ms of GPU work per frame before, 33 ms after, taken before the review
  fixes and not repeated. Still about 4 times slower than the default renderer. Not tested on 4 GB video memory.
  Walking on that commit: mostly about 20 FPS in Kakariko and in a Castle Town shop.
- Texture layouts changed only for textures a shader reads (`568caa2e1`): old and new alternated every 30 frames within one run,
  two runs, 23 blocks each. New is 1.6 (+-0.9) and 1.2 (+-0.7) ms faster per frame. GPU time is the same.
  Frames took 52 to 56 ms (18 to 19 FPS) in these runs.
- **Correction:** the GPU is no longer the limit. It works about 21 ms of a 53 ms frame when other programs leave it alone, and
  up to 48 ms when they do not. The "10 ms between passes" reported before was mostly waiting that landed on a different
  step in each run, not a cost of the barriers.
- CPU samples on `568caa2e1`: the six game cores wait 33 to 39% of their time for the one lock around Direct NVN.
- One lock split into locks per kind of call (`68bf77a60`): old and new alternated every 30 frames within one run, standing in Kakariko,
  11 pairs. Median frame 52.5 ms before, 45.8 ms after, 6.6 (+-0.4) ms less; every pair was faster. GPU time is the same (21.8 ms).
  That is about 22 FPS, still about 3 times slower than the default renderer (70 FPS).
- CPU samples after the split: the six game cores wait 11 to 17% of their time for a lock, 33 to 39% before.
- Recordings that can end during a replay (`faab0e954`): 0.8 (+-0.8) ms, not measurable. Kept as a step towards a replay thread.
- A lock per memory pool (`9a89733f3`): -0.5 (+-0.5) ms, not measurable. Needed for the replay thread.
- Replay on its own thread (`5d5925ec2`): 4.1 (+-0.9) ms less, 46.4 to 42.5 ms, standing in Kakariko, 11 pairs, quiet PC.
- Fewer calls that stop the replay thread (`d5039f08d`): not measured alone on a quiet PC.
- Long submissions in parts (`d31ec4f21`): one run cycling three modes every 30 frames, 21 to 22 blocks each in which other programs used
  less than 1.5 CPU cores. Neither: 50.3 ms. Replay thread only: 49.0 ms. Thread and parts: 44.3 ms (about 23 FPS). Parts save 5.3 (+-0.7) ms
  against the thread alone. In this run the thread alone saved 1.4 (+-1.1) ms, not clearly measurable.
  Parts of 60, 150 and 400 draws differ by about 1 ms. The PC was in use, so these numbers are higher than on a quiet PC.
- ASTC textures kept as BC3 instead of RGBA8 (`101b58d44`): the game had allocated 8.2 GB of GPU memory on an 8 GB card, and 1.7 GB of it
  sat in system memory. Now 5.1 GB, of which 0.1 GB. Private memory 12.0 to 8.9 GB. Frames went from 44 to 59 ms down to 37 to 39 ms, compared
  across separate runs (old and new cannot alternate in one run).
- `17c5ccc1e`, one run standing still: 26.3 to 27.3 ms per frame (about 38 FPS), 5.7 GB of video memory in use on the whole card, about 1 GB of it by
  other programs. An hour earlier `0d9b9b440` took about 32 ms and `b2f67b529` about 30 ms, with more programs on the GPU.
- Gains since `749e7f90d`, each alternated within one run: called lists looked up once 2.9 (+-0.3) ms (`fc2c2e505`), synced buffers remembered 2.0
  (+-0.5) ms (`b80befac3`), draws trimmed 1.1 (+-0.5) ms (`d6568d724`), tables that never move 0.7 (+-0.3) ms (`75e8cd33f`). Separate runs still vary
  from 27.5 to 32 ms, so their sum is not visible there.
- Timelines of both renderers: the game's own CPU threads limit Direct NVN. 26.3 ms of guest CPU work per frame on the critical path, 8.5 ms with the
  default renderer.
- Finding the bytes to send without building a set (`749e7f90d`): old and new alternated within one run, 48 pairs. 2.2 (+-0.3) ms less per frame,
  34.9 to 32.7 ms (about 30 FPS). Not compared with the default renderer again.
- Tried and dropped: flushes that hold a pool's lock for 64 KiB at a time, 0.5 (+-0.2) ms slower.
- CPU samples of the replay thread on `101b58d44`: 15% idle, 68% our own code, 16% driver work, 1% waiting for a lock in the driver. The 18% before
  was gone once video memory was no longer overfull. Destroying Vulkan objects costs 0.6 ms per frame, so reusing images is not worth it.
- Tried and dropped: skipping unchanged binds, reusing descriptor sets and caching framebuffers, 0.2 (+-0.4) ms. Only 9% of sets repeat.
- Tried and dropped: polling the fence instead of waiting in the driver, 0.7 (+-0.3) ms slower.
- Before that, on `d31ec4f21`: 21% idle, 49% our own code, 18% waiting for a lock in the driver, 12% driver work. About a
  fifth of its working time destroys Vulkan objects that finished submissions no longer need. Replay costs 26 to 27 ms per frame.
- Four more runs were thrown away: another project compiled and ran tests on the PC at the same time.
- Tried and dropped: remembering recent lookups in replay, 0.5 (+-0.8) ms.
- Tried and dropped: hardware float atomics on NVIDIA. The shader went from 0.15 to 0.02 ms, about 0.14 ms per frame.
- Castle Town, inside a shop, on `2444d49de`: about 16 FPS while walking (one run, no default renderer run to compare).
