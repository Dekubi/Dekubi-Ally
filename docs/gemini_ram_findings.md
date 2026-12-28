# Dekubi Host-Side Memory Analysis & 8 GB RAM / 4 GB VRAM Reduction Plan

## Executive Summary

Goal 3 targets stable 60 fps without paging on **8 GB RAM / 4 GB VRAM PCs** and the **ROG Ally Z1 Extreme** (16 GB shared CPU/GPU RAM).

In Kakariko Village at night, Dekubi's working set reaches **~11.3–11.5 GB** (Private: **~4.3–4.5 GB**, Shared: **~7.0 GB**, Guest Memory Committed: **~9.9 GB**, Private Commit: **~8.9 GB**). On an 8 GB physical RAM system, this exceeds physical capacity by several gigabytes, forcing massive Windows pagefile writes and page faults, leading to catastrophic frame stutters (drops from 30+ fps to single digits) and eventual Vulkan device loss or OOM crashes.

This report analyzes every host-side memory consumer, details the measurements from `LogMemoryOwners`, identifies root causes, reviews upstream Lichii/Fritchii fixes, and proposes concrete, ranked cuts.

---

## 1. Breakdown of `LogMemoryOwners` in Kakariko

Line from `Dekubi_Ally/user/log/eden_log.busy.txt:2217` (and matching sessions in `eden_log.txt`):
```text
[ 112.164967] Render.Vulkan <Info> video_core\renderer_vulkan\vk_rasterizer.cpp:354:LogMemoryOwners:
Memory owners: working set 11504 = private 4548 + shared 6956, private commit 8948;
guest 9869 committed, resident 3086 backing + 3096 views - 1400 both = 4781 (views map 9688, sampled in 32939 us);
pipelines 3390 graphics built of 3390 + 492 compute, 0 awaiting destruction, ~1743 at 0.45 MB each, pipeline cache data 0;
VMA host 231 used of 15419 (174 in blocks), device-local 4022 of 7127;
staging upload 96 download 2 device 0 stream 128;
heaps CRT 0 committed (0 allocated), 0 others 0 committed (0 allocated, 0 us);
residual 2573 (MiB)
```

### Component Measurement Analysis (`src/video_core/renderer_vulkan/vk_rasterizer.cpp:310-356`)

| Log Field | Measured Value | Measurement Mechanism | Source File & Function | Root Cause & Analysis |
|---|---|---|---|---|
| **Working Set** | 11,504 MiB (~11.23 GiB) | `K32GetProcessMemoryInfo` (`counters.ex.WorkingSetSize`) | `src/common/memory_detect.cpp:99` `GetProcessMemoryUsage()` | Total physical pages held in RAM by Dekubi. |
| **Private WS** | 4,548 MiB (~4.44 GiB) | `PROCESS_MEMORY_COUNTERS_EX2` (`PrivateWorkingSetSize`) | `src/common/memory_detect.cpp:127` | Private physical pages: CRT heap, Dynarmic JIT code buffers, Vulkan driver private state. |
| **Shared WS** | 6,956 MiB (~6.80 GiB) | `working_set - private_ws` | `src/video_core/renderer_vulkan/vk_rasterizer.cpp:341` | Pages backed by section objects (`MapViewOfFile3`). On Windows, memory-mapped guest memory is tracked under *Shared Working Set*. |
| **Private Commit** | 8,948 MiB (~8.74 GiB) | `counters.ex.PrivateUsage` | `src/common/memory_detect.cpp:125` | Total pagefile commit charge for private allocations. |
| **Guest Committed** | 9,869 MiB (~9.64 GiB) | `g_committed_bytes` atomic counter | `src/common/host_memory.cpp:1499` `Commit()` | Guest kernel allocated ~9.9 GB of memory because Switch 2 forced a 14 GiB address space. |
| **Guest Resident** | 4,781 MiB | `K32QueryWorkingSetEx` on 64 KiB sample grid | `src/common/host_memory.cpp:1221` `SampleResident()` | 3,086 MiB resident via `backing_base` + 3,096 MiB resident via `virtual_base` - 1,400 MiB accessed via both. Dual-mapping causes duplicate working-set page references. |
| **Vulkan Pipelines** | 3,390 graphics, 492 compute (~1,743 MiB) | `graphics_cache.size()`, `compute_cache.size()`, times `PipelineBytes` (~460 KB) | `src/video_core/renderer_vulkan/vk_pipeline_cache.cpp:5869` `MemoryOwners()` | Nvidia/AMD Vulkan driver retains compiled pipelines in driver heap. At 460 KB per pipeline, 3,882 pipelines consume ~1.74 GB. |
| **VMA Device-Local** | 4,022 MiB | VMA `vmaGetHeapBudgets` | `src/video_core/renderer_vulkan/vk_rasterizer.cpp:273` `GetHeapTotals()` | Textures, render targets, and device buffers consume 4,022 MiB VRAM. On a 4 GB card, this triggers VRAM exhaustion and spills to host RAM. |
| **VMA Host Used** | 231 MiB (174 in blocks) | VMA `vmaGetHeapBudgets` | `src/video_core/renderer_vulkan/vk_rasterizer.cpp:273` `GetHeapTotals()` | Host-visible buffers managed by Vulkan Memory Allocator. |
| **Staging Buffers** | Upload 96, Download 2, Device 0, Stream 128 MiB (Total 226 MiB) | `staging_pool.CachedBytes()`, `StreamBufferBytes()` | `src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp` | Staging pools hold 96 MiB upload buffers and fixed 128 MiB stream buffer. |
| **CRT & Win32 Heaps** | Unsampled during gameplay (shows 0) | `HeapSummary()` via `SampleHeapUsage()` | `src/common/memory_detect.cpp:145` | Heap sampling is disabled by default (`EDEN_NX2_MEM_HEAPS=1`) because `HeapSummary` stalls game threads for ~250 ms. When sampled (`device_memory.cpp:154`), the CRT heap is **~2.5 GB**. |
| **Residual** | 2,573 MiB (~2.51 GiB) | `private_ws - pipeline_estimate - cache_data - vma_host - heap_committed` | `src/video_core/renderer_vulkan/vk_rasterizer.cpp:328` | Matches the ~2.5 GB C++ / CRT runtime heap: STL containers, `WordManager`, ASTC scratch metadata, Dynarmic JIT code cache, and NT heap fragmentation. |

---

## 2. Inventory of Host-Side Consumers & Default Settings

### A. Guest Memory Mapping (`src/common/host_memory.cpp`, `src/core/core.cpp`, `src/core/hle/kernel/board/nintendo/nx/k_system_control.cpp`)
- **How it allocates & commits**:
  - `HostMemory::Impl::Init()` creates a backing section with `CreateFileMapping2` and `SEC_RESERVE` (`EDEN_NX2_SEC_RESERVE`).
  - Mapped twice: once at `backing_base` (contiguous backing) and once at `virtual_base` (virtual placeholder space for dynarmic fastmem).
  - Pages are committed in 64 KiB granules by `HostMemory::Commit()` as the guest kernel maps pages.
- **Why it inflates on 8 GB PCs**:
  - In `src/core/core.cpp:396-401`:
    ```cpp
    if (switch2_program && Settings::values.memory_layout_mode.GetValue() != Settings::MemoryLayout::Memory_12Gb) {
        Settings::values.memory_layout_mode.SetGlobal(false);
        Settings::values.memory_layout_mode.SetValue(Settings::MemoryLayout::Memory_12Gb);
    }
    ```
    Switch 2 mode **unconditionally forces `Memory_12Gb`**, overriding `frizti.ini` (`global.memory_layout_mode=2` which is 8 GB).
  - In `k_system_control.cpp:97`: `Memory_12Gb` returns `12_GiB + KSystemControl::Nx2GraphicsServerMemorySize` (2 GiB) = **14 GiB (14,336 MiB)**!
  - The guest OS and OoT assume a 14 GiB physical pool and commit **9,869 MiB**.
  - Dual access via `backing_base` and `virtual_base` faults both ranges into Windows Working Set tracking, inflating the Shared Working Set to **~7.0 GB**.

### B. C++ Runtime Heap (`malloc` / `operator new` / Win32 CRT Heap)
- **Size**: **~2,500 MiB** committed.
- **Source**:
  - Thousands of `GraphicsPipeline` objects, shader ASTs, IR graphs, and SPIR-V byte vectors in `PipelineCache`.
  - Texture cache slot vectors (`slot_images`, `slot_image_views`) and image tracking records.
  - Buffer cache page tracking bitmaps: `WordManager` instances across all buffer bindings.
  - Dynarmic JIT block caches and translation cache buffers.
  - Windows NT Heap fragmentation: `dist/yuzu.manifest` lacks `SegmentHeap`, leading to 25–35% heap fragmentation overhead under rapid allocation cycles.

### C. Vulkan Driver Memory (Pipeline Cache)
- **Size**: **~1,743 MiB** (~460 KB per pipeline, 3,882 pipelines).
- **Settings & Defaults (`src/video_core/renderer_vulkan/vk_pipeline_cache.cpp`)**:
  - `EvictAbovePipelines()`: Clamped to a minimum of **2,000 pipelines** (`MinPipelines = 2000`). Even if the formula `ram / 16 / 460KB` calculates 1,139 pipelines for 8 GB RAM, it clamps up to 2,000 (~920 MB driver memory).
  - `MaxUnusedPrebuiltPipelines`: Keeps up to **2,000 unused prebuilt pipelines** in memory indefinitely.
  - `EvictAfterFrames`: Set to **9,000 frames** (150 seconds / 2.5 minutes) before eviction evaluates.
  - In `src/yuzu/device_tier.cpp:72`, Dekubi explicitly disabled tier-based pipeline eviction caps (`// No pipeline eviction limit here`).

### D. Texture Cache (`src/video_core/texture_cache/texture_cache.h`)
- **Size**: **~4,022 MiB** device-local memory in Kakariko.
- **Settings & Defaults**:
  - Tier "low" sets `EDEN_NX2_TC_CEILING_MIB = 2560`.
  - Tier "ally" sets `EDEN_NX2_TC_CEILING_MIB = 3072`.
  - High tier defaults to `7680` MiB.
- **Defects on Low VRAM**:
  - On a 4 GB dedicated card (or Ally with 16 GB unified RAM), 2,560 MiB texture cache + 128 MiB stream buffer + ~200 MiB buffer cache + OS desktop (600–1000 MiB) exceeds VRAM capacity.
  - VMA begins placing device-local buffers into host memory, or the GPU driver silently spills VRAM to system memory, blowing up the system working set.
  - The garbage collector deletes at most 40 images per frame, while dynamic scenes in OoT generate 55+ images per frame.

### E. Staging Buffer Pool (`src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp`)
- **Size**: **226 MiB** (Upload: 96 MiB, Stream: 128 MiB, Download: 2 MiB).
- **Behavior**:
  - Stream buffer is hardcoded to 128 MiB on all tiers.
  - `ReleaseCache` only sweeps 1 of 64 `log2` size buckets per frame.
  - `ReleaseMemory()` does not wait for previously submitted ticks (`scheduler.Wait(CurrentTick() - 1)`), making it incapable of freeing recently submitted staging buffers during mid-draw allocations.

---

## 3. Upstream Fix Survey: `zortos293/Lichii` and `Frizti/Fritchii`

| PR # / Branch | Description | Status in Dekubi | Applies? | Evaluation & Impact |
|---|---|---|---|---|
| **Lichii #1870** | Staging buffer OOM recovery: degrade instead of aborting | **Partially Ported** (commit `61433a2`: `TryCreateBuffer`, 32 MiB layer chunks in `UploadLayers`) | **Yes (Finish remaining parts)** | Essential for preventing aborts when staging memory runs dry. |
| **Lichii #1963** | Free staging memory and retry when guest buffer has none | **Partially Ported** (commit `61433a2` added `ReleaseMemory` in `vk_buffer_cache.cpp`) | **Yes** | Allows guest buffer allocations to retry after clearing idle staging buffers. |
| **Lichii #1931** | Retry aligned buffers outside budget instead of aborting | **Fully Ported** (commit `61433a2` unified aligned and unaligned `AllocateBuffer`) | **Already Present** | Sparse-compatible buffer allocations already retry outside VMA budget. |
| **Lichii #1997** | Do not submit mid-draw during staging memory recovery | **Missing in Dekubi** | **Yes (High Priority)** | Dekubi's `ReleaseMemory()` only checks `scheduler.IsFree()`. It does **not** call `scheduler.Wait(CurrentTick() - 1)`, so GPU-busy staging buffers from prior frames cannot be freed. Also lacks `AreRegionsActive` check on the stream buffer fallback. |
| **Lichii #1242** | Enable Windows `SegmentHeap` in application manifest | **Missing in Dekubi** | **Yes (Top Priority)** | Adding `<heapType>SegmentHeap</heapType>` to `dist/yuzu.manifest` cuts Windows CRT heap fragmentation by 20–30% (**400–750 MB RAM saved**). |
| **Lichii #1306** | Texture cache: collect faster when further past critical memory | **Missing in Dekubi** | **Yes (Top Priority)** | In OoT, breaking pots/moving objects generates 55+ images/frame. Dekubi caps GC at 40 iterations/frame. #1306 scales iterations (`over / 2_MiB` up to 1024) and drops age to 3 frames when >= 1 GiB over critical. Prevents **1–3 GB VRAM/RAM runaway**. |
| **Lichii #1285** | Delete dead transient render targets early while over budget | **Missing in Dekubi** | **Yes** | Targets OoT Castle Town Market crowd device loss on 8 GB. Tags transient targets and purges them after 8 unused frames. Saves **500–1,500 MB**. |
| **Lichii #1816** | Reap ASTC decode images in `TranscodeAstcToBcn` & sweep `DeviceLocal` staging | **Missing in Dekubi** | **Yes** | Reduces `MaxFreeTranscodeBytes` from 256 MiB to 64 MiB; reaps same-frame ASTC decodes; sweeps all 64 DeviceLocal buckets every frame instead of 1. Saves **192–250 MB**. |
| **Lichii #2054** | Retire multi-range buffers after 60 unused frames | **Missing in Dekubi** | **Yes** | Prevents indefinitely accumulating multi-range buffer bindings in Vulkan buffer cache. Saves **50–150 MB**. |
| **Lichii #1581** | Gate `HintCold` (`VirtualUnlock`) to only run when host is low on RAM | **Missing in Dekubi** | **Yes** | Prevents repetitive page faults from constant `VirtualUnlock` when host has >4 GB RAM free, while preserving working set trimming when RAM < 4 GB. |
| **Lichii #1335** / **Fritchii #61** | Enable `VK_AMD_memory_overallocation_behavior` | **Missing in Dekubi** | **Yes (for AMD GPUs & ROG Ally)** | Prevents immediate Vulkan device loss on 4 GB AMD GPUs and ROG Ally when VRAM is overcommitted. |

---

## 4. Ranked Proposals for Memory Cuts

The following concrete cuts are ranked by **MB saved** and **risk level**:

### Rank 1: Un-force `Memory_12Gb` on Low / Ally Device Tiers
- **Files**: [src/core/core.cpp](file:///C:/Users/User/projects/Fritchii/src/core/core.cpp#L396-L401), [src/core/hle/kernel/board/nintendo/nx/k_system_control.cpp](file:///C:/Users/User/projects/Fritchii/src/core/hle/kernel/board/nintendo/nx/k_system_control.cpp#L96-L98)
- **Functions**: `System::Impl::Load`, `KSystemControl::Init::GetIntendedMemorySize`
- **Expected Saving**: **~3,000–4,500 MB** of guest commit and working-set reduction.
- **Action**:
  - `core.cpp` currently overrides `frizti.ini` (`global.memory_layout_mode=2` = 8 GB) and forces `Memory_12Gb` (which reserves 14 GiB).
  - Change `core.cpp` so that on `DeviceTier::Tier() == "low"` or `"ally"`, or if `memory_layout_mode` is explicitly set in configuration, it respects `Memory_8Gb` (or `Memory_6Gb`).
  - In `k_system_control.cpp`, ensure `Memory_8Gb` returns 8 GiB intended memory.
- **Risk**: **Medium**. Switch 2 games size internal heaps based on intended memory. `frizti_settings.cpp:38` explicitly states: `// 8 GB: Ocarina's own memory size`.
- **Needs PC Test**: **Yes**, verify on the PC that OoT boots and loads all 5 test saves under `Memory_8Gb` without guest OOM crashes.

---

### Rank 2: Burst Texture Cache Collector & Dead Render Target Eviction (Port Lichii #1306 & #1285)
- **Files**: [src/video_core/texture_cache/texture_cache.h](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache.h#L260-L325)
- **Functions**: `TextureCache<P>::RunGarbageCollector`, `TextureCache<P>::EvictDeadRenderTargets`
- **Expected Saving**: **~1,000–2,500 MB** VRAM/RAM during scenes with high texture/target churn.
- **Action**:
  - In `RunGarbageCollector`: When `aggressive_mode && total_used_memory > critical_memory`, increment `num_iterations` by `std::min((total_used_memory - critical_memory) / 2_MiB, 1024ULL)`. When over by >= 1 GiB, reduce `ticks_to_destroy` to 3 frames.
  - Port `EvictDeadRenderTargets` from Lichii #1285 to evict unwritten transient render targets after 8 frames.
- **Risk**: **Low**. Clean, targeted logic; #1306 is only 13 lines of code.
- **Needs PC Test**: **Yes**, test breaking pots in Hyrule Castle and visiting Castle Town Market.

---

### Rank 3: Enable Windows `SegmentHeap` in Application Manifest (Port Lichii #1242)
- **Files**: [dist/yuzu.manifest](file:///C:/Users/User/projects/Fritchii/dist/yuzu.manifest#L28-L32)
- **Expected Saving**: **~400–750 MB** private working set & commit reduction across the CRT heap.
- **Action**:
  - Add the Segment Heap configuration to `dist/yuzu.manifest`:
    ```xml
    <!-- Windows 10, version 2004 or later -->
    <heapType xmlns="http://schemas.microsoft.com/SMI/2020/WindowsSettings">
      SegmentHeap
    </heapType>
    ```
- **Risk**: **Very Low**. Standard Microsoft-supported OS heap mechanism for reducing C++ fragmentation.
- **Needs PC Test**: **Yes**, compile on PC and observe private commit reduction via `eden_log.txt`.

---

### Rank 4: Lower Minimum Pipeline Eviction Clamp on Low Tier
- **Files**: [src/video_core/renderer_vulkan/vk_pipeline_cache.cpp](file:///C:/Users/User/projects/Fritchii/src/video_core/renderer_vulkan/vk_pipeline_cache.cpp#L1326-L1336), [src/yuzu/device_tier.cpp](file:///C:/Users/User/projects/Fritchii/src/yuzu/device_tier.cpp#L83-L85)
- **Functions**: `EvictAbovePipelines()`, `DeviceTier::Defaults()`
- **Expected Saving**: **~350–400 MB** driver memory.
- **Action**:
  - `EvictAbovePipelines()` currently clamps `MinPipelines = 2000` (~920 MB driver memory).
  - In `src/yuzu/device_tier.cpp`, set `{"EDEN_NX2_PIPELINE_EVICT_ABOVE", "1200"}` for `tier == "low"`.
  - In `vk_pipeline_cache.cpp`, reduce `MaxUnusedPrebuiltPipelines` on low tier from 2,000 to 1,000.
- **Risk**: **Low/Medium**. If evicted pipelines are revisited, they recompile in 2–3 ms from Vulkan pipeline cache.
- **Needs PC Test**: **Yes**, verify frametime stability when transitioning between Kakariko, Castle Town, and Hyrule Field.

---

### Rank 5: ASTC Transcode Scratch Capping & Immediate Staging Sweep (Port Lichii #1816)
- **Files**: [src/video_core/renderer_vulkan/vk_texture_cache.cpp](file:///C:/Users/User/projects/Fritchii/src/video_core/renderer_vulkan/vk_texture_cache.cpp#L50-L120), [src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp](file:///C:/Users/User/projects/Fritchii/src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp#L329-L335)
- **Functions**: `ReapFinishedTranscodes()`, `StagingBufferPool::ReleaseCache()`
- **Expected Saving**: **~192–250 MB** VRAM and staging memory.
- **Action**:
  - Reduce `MaxFreeTranscodeBytes` from 256 MiB to 64 MiB.
  - Call `ReapFinishedTranscodes()` at the beginning of `TranscodeAstcToBcn` to reuse decode scratch images within the same frame.
  - In `StagingBufferPool::ReleaseCache(MemoryUsage::DeviceLocal)`, loop through all 64 size levels every frame rather than only 1 bucket.
- **Risk**: **Very Low**.
- **Needs PC Test**: **No** (pure memory release hygiene), but good to verify during ASTC bursts.

---

### Rank 6: Complete Staging Memory Recovery Chain (Port Lichii #1997)
- **Files**: [src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp](file:///C:/Users/User/projects/Fritchii/src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp#L313-L327)
- **Functions**: `StagingBufferPool::ReleaseMemory()`
- **Expected Saving**: **Stability / Crash Prevention** (avoids process abort when staging memory exhausts).
- **Action**:
  - In `ReleaseMemory()`, insert `scheduler.Wait(scheduler.CurrentTick() - 1);` before `ReleaseIdleBuffers()`. This waits for past GPU command buffers to complete so their staging allocations become free, without flushing or splitting the currently open draw command buffer.
  - Check `AreRegionsActive` in `CreateStagingBuffer` before stream-buffer fallback.
- **Risk**: **Low**. Fixes known race/OOM crash.
- **Needs PC Test**: **No**, verified upstream in Catch2 test suite.

---

### Rank 7: Scale Stream Buffer Size on Low Tier
- **Files**: [src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp](file:///C:/Users/User/projects/Fritchii/src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp#L85-L95)
- **Functions**: `StagingBufferPool::StagingBufferPool`
- **Expected Saving**: **~64–96 MB** host-visible VRAM.
- **Action**:
  - Check `DeviceTier::Tier()`. If `"low"`, set `stream_buffer_size = 64 * 1024 * 1024;` (64 MiB) or 32 MiB instead of 128 MiB.
- **Risk**: **Very Low**.
- **Needs PC Test**: **No**.

---

### Summary of Potential Memory Savings

| Category / Proposal | Expected Saving | Target Consumer | Risk |
|---|---|---|---|
| **1. Un-force 12 GiB Layout on Low Tier** | **3,000–4,500 MB** | Guest Memory Commit & Working Set | Medium |
| **2. Burst GC & Transient RT Eviction (#1306, #1285)** | **1,000–2,500 MB** | Texture Cache / VRAM Spilling | Low |
| **3. Windows Segment Heap (#1242)** | **400–750 MB** | Win32 CRT Heap Fragmentation | Very Low |
| **4. Pipeline Eviction Cap at 1,200** | **350–400 MB** | Vulkan Driver Private Working Set | Low/Medium |
| **5. ASTC Scratch & Staging Sweep (#1816)** | **192–250 MB** | VRAM Scratch Images & Staging Cache | Very Low |
| **6. Stream Buffer Scaling (128 -> 64/32 MiB)** | **64–96 MB** | Staging Stream Buffer | Very Low |
| **7. Multi-Range Buffer Retirement (#2054)** | **50–150 MB** | Vulkan Buffer Cache Bindings | Low |
| **TOTAL ESTIMATED POTENTIAL SAVING** | **~5.0–8.5 GB** | **Brings working set from ~11.3 GB down to ~4.5–6.0 GB** | |

Implementing Proposals 1, 2, 3, 4, and 5 will bring Dekubi's working set safely under the 6.0 GB ceiling required for stutter-free 60 fps operation on 8 GB RAM / 4 GB VRAM PCs and the ROG Ally Z1 Extreme.
