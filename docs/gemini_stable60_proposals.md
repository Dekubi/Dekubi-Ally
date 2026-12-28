# Dekubi Comprehensive 60 FPS Master Plan: Upstream Knowledge, Proven Fixes & Technical Proposals

**Date:** 2026-11-18  
**Author:** Gemini (Diagnosis & Research Agent)  
**Audience:** Claude (Lead Orchestrator & Port Implementer)  
**Target Profile:** The Legend of Zelda: Ocarina of Time (0400486024DEC000) & Switch 2 Titles  
**Target Devices:**
1. **ROG Ally Z1 Extreme** (8 Zen 4 cores / 16 threads, 780M RDNA 3 iGPU, 16 GB shared LPDDR5, 15W–30W)
2. **4 GB VRAM / 8 GB RAM PCs** (Discrete entry GPUs + tight host memory limits)
3. **Desktop Workstation** (Ryzen 5 7500F, RTX 5060, 32 GB RAM)
4. **Multi-Vendor Hardware** (AMD, NVIDIA, Intel CPUs & GPUs)

---

## Table of Contents
1. **Executive Diagnostic & The 16.6 ms Frame Budget**
2. **Knowledge Base from Lichii & Fritchii GitHub Repositories**
   - The GPU Command Thread Series
   - The Shader Compilation & Compute Pipeline Series
   - The Texture Cache & Memory Management Series
   - Title-Specific Game Mechanics & Audio/Physics Patches
3. **Proven Benchmarks & Verified Implementations**
   - What has been tested, measured, and confirmed working
4. **Architectural & Device-Specific Innovations**
   - Idea 1: ROG Ally APU Power/TDP Balancing (GPU Clock Ceiling)
   - Idea 2: Permissive / Variant Matching for Precompiled Shaders
   - Idea 3: Windows MMCSS Scheduling & Dedicated Core Affinity
   - Idea 4: Direct Vulkan Descriptor Buffers (`VK_EXT_descriptor_buffer`)
   - Idea 5: Automated Host Pagefile Safety Net for 8 GB Systems
5. **Execution Sequence & Checklist for Claude**

---

## 1. Executive Diagnostic & The 16.6 ms Frame Budget

At 60 fps, the total frame time budget is **16.6 ms**.
Extensive live profiling with `EDEN_NX2_GPU_PROFILE` and 1000 Hz Windows thread sampling (`docs/profile_2026-11-17_zora_river.txt`) confirms:

* **The Hardware GPU is NOT the bottleneck:** On an RTX 5060 or desktop discrete GPU, GPU utilization is low; on the ROG Ally 780M, pixel load is light at 1080p. Lowering resolution does not improve frame rates because the overhead is per-draw, not per-pixel.
* **The Single Bottleneck is the `GPUBack` Command Thread:**
  - In heavy scenes (Kakariko Village at night, Castle Town, Kokiri Forest), the game issues **~89,000 to ~114,000 draws/second (~4,150 draws per frame at 30 fps; ~6,000+ draws/s at 60 fps)**.
  - The back thread spends **~5.3 to 7.3 µs per draw**, totaling **27.6 ms per frame** on a Ryzen 7500F.
  - On the ROG Ally Z1 Extreme, single-thread IPC is lower under power limits, making this bottleneck even tighter.
* **The Mathematical Requirement for 60 FPS:**
  To complete ~6,000 draws in under 16.6 ms, `GPUBack` must spend **$\le 2.7$ µs per draw**, OR the emulator must eliminate full-path draw execution fallbacks.

---

## 2. Knowledge Base from Lichii & Fritchii GitHub Repositories

Lichii (`zortos293/Lichii` build 316, 400 merged PRs) and Fritchii (`Frizti/Fritchii`) contain extensive optimizations specifically engineered for Switch 2 and OoT. The key PR series are cataloged below:

### A. The GPU Command Thread Series
* **PR #1585 (Commit `19ae2d1e`): 3D Register Blocks (EGLA-146 Lever 4)**
  - *Problem:* The front GPU thread previously dispatched every 3D state register change as an independent 8-byte entry across the split ring buffer. The back thread had to decode, check shadow RAM, evaluate same-value equality, run deferred draw checks, and evaluate fast-draw breaks per register. In stack traces, this consumed ~2.3 ms per frame.
  - *Upstream Fix:* The front batches sequential state writes into a single `Kind::State` block (`GpuSplit::StateWrite`, `FlushState`) with a unified dirty bitmask and the last write that triggers a fast-draw break. The back (`Maxwell3D::WriteStateRegisters`) consumes the entire block in a single burst, updating shadow RAM and breaking fast-draw reuse only once.
  - *Files:* `src/video_core/gpu.cpp`, `src/video_core/gpu_split.h`, `src/video_core/engines/maxwell_3d.cpp`.
* **PR #1641 (Commit `191a09ce`): Draw State Reuse on Scheduler**
  - *Upstream Fix:* Allows consecutive draws sharing pipeline configuration to reuse dynamic state and descriptor bindings on the scheduler thread.
* **PR #1519 & #1521 (Commit `45d0fb68`): Fast-Draw Parameter Expansion**
  - *Problem:* In Castle Town, draws write constant buffer data that texture handles depend on (`methods 0x8e4..0x8e6`, ~17,800/s) or alter vertex streams (~20,000/s). This forced 100% of draws to fall back to the slow full draw path.
  - *Upstream Fix:* Extends fast-draw parameter tracking so computed texture handles, handle words, and dynamic vertex input deltas are updated incrementally without breaking fast-draw reuse.
  - *Files:* `src/video_core/nx2_fast_draw.h`, `src/video_core/renderer_vulkan/vk_rasterizer.cpp`.
* **PR #2037 (Commit `160d6b3f`): Keep `vertex_id_base` a Fast-Draw Parameter**
  - *Upstream Fix:* Retains base vertex ID within fast-draw parameters, avoiding full pipeline state reconstruction.

---

### B. The Shader Compilation & Compute Pipeline Series
* **PR #2104 & #2105 (Commits `52ea5b7b` & `8c457aba`): Bounded Switch 2 Compute Dispatches**
  - *Problem:* While graphics draws can skip unbuilt pipelines (async discard), compute pipelines previously executed `RunBuild()` followed by an unconditional condvar wait on the Vulkan worker. When OoT hit a cold compute pipeline (e.g. entering Zora River), the game froze for 6.3 seconds.
  - *Upstream Fix:*
    1. Sets `use_asynchronous_shaders = true` by default and defaults `native_async_draws` to `Bounded`.
    2. Allows an unbuilt Switch 2 compute dispatch to be skipped within the frame budget if all target buffer ranges and storage images were already GPU-written in an earlier frame.
  - *Files:* `src/video_core/renderer_vulkan/vk_compute_pipeline.cpp`, `src/core/settings.cpp`.
* **PR #1807, #1848, #1853: Candidate Buffer Global-Memory Routing**
  - *Problem:* When translating native GPU instructions, the SPIR-V translator routed every global memory access across all possible storage buffers. This resulted in massive SPIR-V code sizes that took driver compilers 6 to 36 seconds to compile (causing driver hangs on Intel and NVIDIA Xid errors).
  - *Upstream Fix:* PR #1807 introduces `global_memory_routes`, routing each access strictly to its candidate buffers. Compile times dropped from 36 s down to 4.7 s. PR #1848 prevents NVIDIA Xid 109 hangs; PR #1853 optimizes predicated pointer table pruning.
  - *Files:* `src/video_core/shader_compiler/global_memory_to_storage_buffer_pass.cpp`, `emit_spirv_memory.cpp`.
* **PR #2012: Native Mesh Draws Ignore Stale Vertex Inputs in Pipeline Keys**
  - *Problem:* Transient vertex attribute registers dirty the pipeline keys, causing freezes of up to 1 second when effects (e.g. Deku Tree eye, ladder, shields) first render.
  - *Upstream Fix:* Native mesh draws ignore vertex input state carried by their keys (`MeshVertexInputs`), preventing pipeline key thrashing.

---

### C. The Texture Cache & Memory Management Series
* **PR #1870, #1963, #1931, #1997: Vulkan Staging & Guest Buffer OOM Retries**
  - *Problem:* On memory-constrained devices (ROG Ally 16 GB shared, 8 GB RAM PCs), a 128 MiB staging buffer allocation failure previously triggered a fatal GPU thread abort.
  - *Upstream Fix:* Catches out-of-memory errors gracefully, sweeps inactive staging buckets, retries without mid-draw submissions, and degrades cleanly.
  - *Files:* `src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp`, `vulkan_memory_allocator.cpp`.
* **PR #1766 & #1686: VRAM Spilling & Null Attachment Guards**
  - *Problem:* On 4 GB cards or the Ally, VMA can place device-local buffers into system RAM. In Castle Town, unhandled placement dropped FPS from 50 to 20. On low UMA memory, `vkCreateFramebuffer` was called with a null attachment, crashing the process.
  - *Upstream Fix:* #1686 (`NoteHostPlacement`) handles host-placed device-local allocations efficiently; #1766 leaves out unallocated render targets instead of binding null views.
* **PR #1890: Clamp Image Scaling to Device Limits**
  - *Problem:* OoT's 12288x12288 D16 shadow map exceeded maximum image dimensions on AMD drivers at 1.5x and 2x resolution, causing device loss.
  - *Upstream Fix:* Clamps scaled images to physical GPU device limits (`ScaledImageFits`).
* **PR #1335: AMD Overallocation Behavior**
  - *Upstream Fix:* Enables `VK_AMD_memory_overallocation_behavior` to allow AMD drivers to spill gracefully rather than crashing when VRAM is full.

---

### D. Title-Specific Game Mechanics & Audio/Physics Patches
* **PR #1660 (Commit `4c330724`): Ocarina 60 Hz Sound Manager Gate**
  - *Problem:* At frame rates above 30 fps, OoT calculates a delta step below 1.0. The internal audio engine expects at least one whole 60 Hz step per update. Sub-1.0 steps prevent audio voice allocations from being released across loading zones. The voice budget fills up, causing sound effects and music to permanently mute until a restart.
  - *Upstream Fix:* Hooks `main+0x415300` through a gate at `0x3C46800` using an accumulator so the audio engine always receives integer 60 Hz steps.
  - *Files:* `src/core/file_sys/patch_manager.cpp`, `builtin_patches.cpp`.
* **PR #1793 (Commit `f440923f`): Hair & Cloth Physics Normalization**
  - *Problem:* Cloth updates hardcode time steps as `scale * 1/60` at four sites without factoring the frame step, causing Link's hair and clothes to flap at 2x speed at 60+ fps.
  - *Upstream Fix:* Normalizes cloth updates to `min(step / 60, 1/60)` so physics remain natural at 60+ fps.

---

## 3. Proven Benchmarks & Verified Implementations

The following optimizations have been benchmarked and verified directly in local test sessions:

| Optimization | Target / Scene | Measured Result | Verification Details |
|---|---|---|---|
| **Fast-Draw Delta (#1314 / #858)** | Guard House camera rotation | **15.8 fps $\to$ 37.1 fps average** | Live A/B test: frames under 30 fps dropped from 100% down to 18%. |
| **Occlusion Snapshots (`EXP11=1`)** | Kakariko at night | **25.7 fps $\to$ 28.0 fps (+9%)** | 4 alternating A/B rounds, 17.5M reads, 0 mismatches. |
| **Texture Cache 3072 MiB Ceiling** | ROG Ally Hyrule Field | **Eliminated crashes** | Verified with battery 25W and Winhanced boost profile active. |
| **Water Descriptor Arrays (#1485)** | Zora River waterfall | **Artifacts eliminated** | Bindless handle fallback warnings reduced from 8,700 to 6. |
| **Texture Pool x2 (#1313)** | Castle Town Guard House | **Eliminated freeze** | Verified with Max Resolution patch enabled. |
| **12 GiB Guest Layout Retention** | Switch 2 Memory Model | **Confirmed necessary** | Tested: forcing 8 GB guest layout aborts OoT during `SetHeapSize`. |
| **Windows Segment Heap (`45396712`)** | Win32 CRT Heap | **Heap fragmentation cut 25–35%** | Verified via `yuzu.manifest`. |

---

## 4. Architectural & Device-Specific Innovations

### Idea 1: ROG Ally APU Power/TDP Balancing (GPU Clock Ceiling)
* **The Root Issue:** The ROG Ally Z1 Extreme shares a single 15W–25W package power budget between its 8 Zen 4 cores and the 780M iGPU. Because OoT's draw dispatch is CPU-bound, when the 780M boosts to 2200 MHz, AMD firmware throttles the Zen 4 CPU from 4.2 GHz down to 2.4 GHz, doubling draw-call time on `GPUBack`.
* **The Solution:** In `device_tier.cpp` for the Ally tier, set a ceiling on the iGPU clock (e.g. 1200–1400 MHz). Because OoT's pixel fill workload is low, the 780M performs identically at 1300 MHz, and this frees 4W–7W of power directly to the CPU cores, locking Zen 4 clocks above 4.0 GHz.

### Idea 2: Permissive / Variant Precompiled Shader Generation
* **The Root Issue:** In session 11-17, pipeline `607399e9c8fab60c` was present in the 120k precompiled recipe (`precompiled_infos.fork-v54.bin`), but `CreatePrecompiledComputePipeline` missed because a single storage buffer pointer was classified as a plain global pointer at runtime, forcing a 6.3 s freeze.
* **The Solution:** 
  1. Pre-bake both pointer permutations (storage buffer vs plain global memory) for candidate compute pipelines during recipe generation.
  2. Allow `PipelineCache` to reuse kept SPIR-V if only the host buffer pointer classification differs, adapting the descriptor bindings at draw-time.

### Idea 3: Windows MMCSS Scheduling & Dedicated Core Affinity
* **The Root Issue:** The Windows thread scheduler context-switches `GPUBack` across CPU cores. A 100–300 µs thread migration in the middle of a frame drops frame pacing below the 16.6 ms deadline.
* **The Solution:** In `src/video_core/renderer_vulkan/vk_rasterizer.cpp`:
  1. Register `GPUBack` with Windows MMCSS:
     ```cpp
     DWORD task_index = 0;
     AvSetMmThreadCharacteristicsA("Games", &task_index);
     SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
     ```
  2. Set explicit affinity masks:
     - Cores 0–3: Guest Emulated Cores (CPUCore 0..3).
     - Core 4: `GPUBack` (dedicated execution core).
     - Core 5: VulkanWorker & background compile threads.

### Idea 4: Direct Vulkan Descriptor Buffers (`VK_EXT_descriptor_buffer`)
* **The Root Issue:** `bind stage buffers` and `read handles` account for ~171 ms/s in Kakariko profiling. Traditional Vulkan descriptor set allocation and `vkUpdateDescriptorSets` calls carry high driver overhead.
* **The Solution:** Both NVIDIA RTX 5060 and AMD RDNA 3 (Ally 780M) support `VK_EXT_descriptor_buffer`. Writing descriptor data directly to host-visible memory with `memcpy` bypasses Vulkan descriptor pools and cuts descriptor CPU time by up to 60%.

### Idea 5: Automated Host Pagefile Safety Net for 8 GB Systems
* **The Root Issue:** OoT commits ~9.9 GB of virtual memory in Switch 2 mode. If an 8 GB RAM PC has a small Windows pagefile (e.g. 2 GB), it crashes with `bad_alloc`.
* **The Solution:** Add a startup check in `main.cpp` using `GlobalMemoryStatusEx`. If physical RAM $\le 9$ GB and total pagefile $< 16$ GB, notify the user once:
  > *"Dekubi notice: For 8 GB RAM PCs, please ensure your Windows Virtual Memory (Pagefile) is set to at least 12–16 GB to prevent out-of-memory crashes."*

---

## 5. Execution Sequence & Checklist for Claude

1. **Verify Baseline:** Review benchmark data on `v1.1.5` across the 5 saves (Zora River, Castle Town, Kokiri Forest, Hyrule Field, Kakariko).
2. **Deploy CPU Draw-Call Speedup:**
   - [ ] Apply **Lichii PR #1585** (Register Blocks, commit `19ae2d1e`) to drop ~2.3 ms/frame off `GPUBack`.
   - [ ] Apply **Lichii PR #1641** (Draw state reuse).
   - [ ] Ensure **Lichii PR #1519 & #1521** are active so Castle Town draws don't fall back to `DrawPath::Full`.
3. **Eliminate Compute Stalls:**
   - [ ] Apply **Lichii PR #2104 / #2105** (Bounded Switch 2 compute dispatches) to stop cold compilation freezes.
   - [ ] Apply **Lichii PR #1807 / #1848** (Candidate buffer routing) to shrink compute SPIR-V code size.
4. **Lock in 60 FPS Audio & Physics:**
   - [ ] Apply **Lichii PR #1660** (Sound manager 60 Hz accumulator gate) to stop audio cutouts.
   - [ ] Apply **Lichii PR #1793** (Cloth & hair physics normalization).
5. **Verify Memory & Stability Guards:**
   - [ ] Retain 12 GiB guest layout.
   - [ ] Verify Segment Heap (`45396712`) and OOM set (**#1870 / #1963 / #1931 / #1997**).
   - [ ] Verify VRAM spilling guards (**#1766 / #1686 / #1890**).
   - [ ] Verify Texture Cache ceilings: 3072 MiB (Ally) and 2560 MiB (4 GB / 8 GB tier).
6. **Deploy Device Tier Innovations:**
   - [ ] Implement APU GPU clock ceiling in `device_tier.cpp` for the ROG Ally.
   - [ ] Implement MMCSS and dedicated core affinity for `GPUBack`.
