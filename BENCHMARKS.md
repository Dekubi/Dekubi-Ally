# Direct NVN Benchmarks — Dekubi Ally

> **Scope & Honesty Notice:** Only synthetic isolated microbenchmarks (`direct_nvn_tests.exe`) have been measured so far. Commercial game A/B comparisons (CPU/GPU frame times, 1%/0.1% lows, RAM/VRAM, cold/warm shader cache, and visual parity against the default LLE GPU renderer) are **not yet available** and will be recorded here once Phase 5/6 emulator integration is complete.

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
*Pending Phase 5 (full emulator `sdk` symbol hook + `Core::Memory::Memory` adapter + Maxwell/Ampere `shader_recompiler` bridge + `PresentManager` hook) and Phase 6 controlled A/B playtesting.*

| Title / Scene | Renderer | Avg FPS | 1% Low | CPU Frame (ms) | GPU Frame (ms) | RAM (GiB) | VRAM (GiB) | Visual Parity |
|---|---|---:|---:|---:|---:|---:|---:|---|
| *Pending Phase 6* | LLE (Default) | — | — | — | — | — | — | Baseline |
| *Pending Phase 6* | Direct NVN | — | — | — | — | — | — | Pending |
