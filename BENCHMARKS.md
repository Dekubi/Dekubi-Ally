# Direct NVN Benchmarks — Dekubi Ally

> **Scope:** section 1 is a synthetic test. Section 2 is a first game comparison: one run per renderer, one spot. 1%/0.1% lows and per-frame CPU/GPU times are not measured yet.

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
- Four more runs were thrown away: another project compiled and ran tests on the PC at the same time.
- Tried and dropped: remembering recent lookups in replay, 0.5 (+-0.8) ms.
- Tried and dropped: hardware float atomics on NVIDIA. The shader went from 0.15 to 0.02 ms, about 0.14 ms per frame.
- Castle Town, inside a shop, on `2444d49de`: about 16 FPS while walking (one run, no default renderer run to compare).
