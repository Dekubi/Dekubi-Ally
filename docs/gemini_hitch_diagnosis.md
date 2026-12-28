# Dekubi v1.1.5 Hitch & Stutter Diagnosis Report

**Date:** 2026-11-18  
**Author:** Gemini (DIAGNOSIS Agent)  
**Target:** Claude (Implementation Agent)  
**Input Log:** `playtest115_log.txt` (Dekubi v1.1.5, git `master-f99b13046d`)  
**Game Tested:** `0400486024DEC000` — *The Legend of Zelda: Ocarina of Time (64-bit)*  
**Host Environment:** AMD Ryzen 5 7500F (6C/12T), NVIDIA GeForce RTX 5060 (Driver 621.14), Windows 11 Build 26300, 32 GiB RAM, 44 GiB Pagefile  
**Session Duration:** ~9.5 minutes (613 seconds)

---

## 1. Hitch Attribution Summary (All 224 Hitches vs Top 40 >100 ms)

Frames where presentation was delayed by >50 ms trigger hitch attribution logging in `common/nx2_hitch.cpp:OnPresent`. Across the entire session, **224 hitches** occurred (totaling **21,582.0 ms** of presenter stalls). Of these, exactly **40 hitches** were severe hitches exceeding **100 ms** (totaling **10,123.1 ms**).

### 1.1 Complete Cause Breakdown Across All Hitches

| Cause | Hitches Present (of 224) | Total Events | Total Time (ms) | Worst Single Event (ms) | Worst Frame Sum (ms) | Notes |
|---|---|---|---|---|---|---|
| **Recompile Repeat** (*code another core had*) | **216** (96.4%) | **870,844** | **14,853.3** | 173.5 | 1,775.8 | CPU JIT recompiling duplicate code |
| **File Reads** (*IStorage::Read*) | **150** (67.0%) | 2,185 | **10,009.4** | 142.8 | 745.9 | Synchronous RomFS/NCA disk I/O |
| **Zero-Page Pass Running** (*ZeroTrim active*) | 16 (7.1%) | 16 | **11,465.0** | 2,369.0 | 2,369.0 | Active background trimming thread |
| **Zero-Page Passes Ended** (*ZeroTrim completed*) | 3 (1.3%) | 3 | **4,192.4** | 2,706.3 | 2,706.3 | Low-priority trim pass duration |
| **Recompile New** (*game code no core had*) | 174 (77.7%) | 235,859 | **3,806.6** | 9.1 | 678.2 | First-time CPU code compilation |
| **Full Drains** (*GpuSplit::Drain / Puller*) | **223** (99.6%) | 9,686 | **3,099.5** | **336.0** | 366.9 | Equal/mask semaphore & fence drains |
| **Host Map** (*VirtualAlloc / MapViewOfFile*) | 138 (61.6%) | 7,090 | **1,544.9** | 192.9 | 389.2 | Virtual memory reservation & mapping |
| **Host Protect** (*VirtualProtect*) | 223 (99.6%) | 112,239 | **1,347.1** | 44.5 | 70.1 | Fastmem page permission toggles |
| **Host Unmap** (*VirtualFree / UnmapViewOfFile*) | 111 (49.6%) | 4,008 | **1,128.1** | 122.9 | 195.5 | Virtual memory reclamation |
| **Memory Walks** (*working set walk*) | 3 (1.3%) | 3 | **841.1** | 757.8 | 757.8 | Memory probe thread sweeps |
| **Read-Backs** (*GPU->CPU sync/download*) | 120 (53.6%) | 448 | **728.4** | 58.9 | 72.7 | Async readback queries |
| **File Read Throttle** | 0 | 0 | 0.0 | 0.0 | 0.0 | Throttle inactive/0 ms |
| **Save Data** | 0 | 0 | 0.0 | 0.0 | 0.0 | Save flushing negligible |
| **Warm Compiles** | 0 | 0 | 0.0 | 0.0 | 0.0 | `EDEN_NX2_JIT_WARM` disabled |

*Note:* Total recompile time (Repeat + New) across all hitches equals **18,659.9 ms** summed across cores. Duplicate recompile accounts for **79.6%** of all recompile time and **78.7%** of all compile events.

---

### 1.2 Breakdown for the 40 Severe Hitches (>= 100 ms)

| Cause | Hitches Present (of 40) | Total Events | Total Time (ms) | Worst Single Event (ms) | Worst Frame Sum (ms) |
|---|---|---|---|---|---|
| **Recompile Repeat** | **40** (100.0%) | 630,118 | **10,925.2** | 173.5 | 1,775.8 |
| **File Reads** | 34 (85.0%) | 1,045 | **5,166.4** | 142.8 | 745.9 |
| **Zero-Page Pass Running** | 3 (7.5%) | 3 | **4,618.0** | 2,369.0 | 2,369.0 |
| **Recompile New** | 38 (95.0%) | 169,501 | **2,843.6** | 9.1 | 678.2 |
| **Zero-Page Passes Ended** | 1 (2.5%) | 1 | **2,706.3** | 2,706.3 | 2,706.3 |
| **Full Drains** | 39 (97.5%) | 1,655 | **1,261.4** | **336.0** | 366.9 |
| **Memory Walks** | 3 (7.5%) | 3 | **841.1** | 757.8 | 757.8 |
| **Host Map** | 31 (77.5%) | 2,400 | **766.1** | 192.9 | 389.2 |
| **Host Unmap** | 27 (67.5%) | 973 | **427.4** | 122.9 | 195.5 |
| **Host Protect** | 39 (97.5%) | 21,493 | **272.0** | 4.1 | 67.3 |
| **Read-Backs** | 26 (65.0%) | 228 | **263.4** | 39.3 | 72.7 |

---

### 1.3 Temporal Clustering vs Standalone Mid-Gameplay Stutters

Analysis of inter-hitch arrival times partitions the 224 hitches into **25 distinct temporal windows** (grouping events within 2.5 seconds of each other):

#### Major Clusters (Area Loads, Scene Transitions, Boot)
- **Cluster 1 (t = 43.8s – 49.7s, duration 5.9s):** **17 hitches, 5 over 100 ms (total stall 2,249.4 ms, worst 395.9 ms).** Boot & intro cutscene setup. Dominated by initial RomFS reads, host memory initialization, page fault bursts (12,626 faults), and ZeroTrim passes.
- **Cluster 5 (t = 377.8s – 387.1s, duration 9.3s):** **49 hitches, 25 over 100 ms (total stall 8,418.4 ms, worst 831.6 ms).** Massive area transition / level load. Over 8.4 seconds of presentations dropped out of a 9.3-second period. Massive file read spikes (745.9 ms in frame 378.6s), massive CPU recompile bursts across cores (all 6 cores pinned 100%), ASTC texture decompression, slow texture clears, and texture render-target relocations.
- **Cluster 10 (t = 422.9s – 428.0s, duration 5.1s):** **18 hitches, 0 over 100 ms (total stall 1,012.2 ms).** Background streaming during area progression.
- **Cluster 13 (t = 458.4s – 466.3s, duration 7.8s):** **29 hitches, 7 over 100 ms (total stall 2,670.0 ms, worst 525.1 ms).** Scene load. Features a single massive GPU full drain of 336.0 ms at t=458.4s, page table exhaustion (`MapPages: Page table block ids are exhausted; validating spans page by page`), and 643 MiB host memory protection changes.
- **Cluster 19 (t = 511.1s – 512.6s, duration 1.5s):** **12 hitches, 2 over 100 ms (total stall 1,271.0 ms, worst 511.1 ms).** Area entrance transition with a 179.7 ms full drain and 66 ms of file reads.
- **Cluster 20 (t = 516.0s – 522.4s, duration 6.4s):** **42 hitches, 0 over 100 ms (total stall 2,696.7 ms).** Pacing and micro-stutter burst (50–88 ms per frame).
- **Cluster 21 (t = 526.9s – 534.0s, duration 7.1s):** **25 hitches, 0 over 100 ms (total stall 1,362.3 ms).** Micro-stutters during exploration.

#### Standalone Stutters (Mid-Gameplay Hitches)
Unlike clustered loading screens where players tolerate waiting, isolated single-frame hitches occur during active gameplay and disrupt player inputs:
- `t = 345.0s` (**93.1 ms**): Video session initialization (`OpenVideoSession` via libdav1d).
- `t = 360.3s – 360.6s` (2 frames: **50.8 ms, 52.8 ms**): Sudden audio/FS read stutter.
- `t = 365.3s – 365.6s` (2 frames: **54.3 ms, 82.4 ms**): GPU split drain burst.
- `t = 414.7s – 414.9s` (2 frames: **51.4 ms, 54.5 ms**): Texture cache join and clear.
- `t = 417.7s` (**50.8 ms**): Mid-combat semaphore drain.
- `t = 442.9s – 443.8s` (2 frames: 50.8 ms, **100.8 ms**): Background ZeroTrim thread holding `placeholder_mutex` during a 15 MiB host mapping.
- `t = 449.9s` (**55.8 ms**), `t = 469.2s` (**53.4 ms**), `t = 472.6s` (**64.4 ms**), `t = 482.7s` (**58.4 ms**), `t = 486.2s` (**52.6 ms**), `t = 500.0s` (**85.0 ms**): Isolated mid-exploration single-frame drops caused by sudden equal/mask semaphore acquire drains and memory page protection faults.
- `t = 539.1s` (**51.5 ms**), `t = 544.5s` (**52.6 ms**), `t = 575.4s` (**50.9 ms**), `t = 585.7s` (**51.6 ms**): Isolated read-back and GPU drain spikes during steady-state walking.

---

## 2. Root Cause Analysis for the Top 3 Causes

### 2.1 Top Cause #1: Dynarmic JIT Duplicate Recompilation across Cores
* **Total Time:** **14,853.3 ms** across 216 hitches (and 10,925.2 ms across the 40 severe hitches).
* **Code Producing It:** `src/dynarmic/src/dynarmic/backend/x64/a64_interface.cpp:268` in `GetBlock()`, classified by `Common::Nx2Hitch::CompileCause()` in `src/common/nx2_hitch.cpp:153`.
* **Underlying Mechanism:**  
  Dekubi emulates a multi-core ARM64 guest (6 CPU cores active for OoT). Currently, each guest core owns an entirely independent Dynarmic JIT instance (`ArmDynarmic64`) with its own private x64 code cache (`BlockOfCode`). When guest threads migrate across cores or when multiple worker threads execute the same engine routines (animation, physics, audio processing), each core encounters basic block cache misses and recompiles the identical ARM64 instructions into x64 machine code from scratch.
* **Correlated Log Evidence:**  
  During the Cluster 5 area transition (t = 377.8s – 387.1s), the hitch lines report all six cores (`CPUCore_0` through `CPUCore_5`) maxing out user CPU time simultaneously (`busiest threads: CPUCore_4 625+31, CPUCore_5 406+78, CPUCore_3 391+31...`). The thread CPU time for the JIT during slow frames frequently exceeds **1,500 ms** summed across cores in a single 250 ms frame interval. Of the 1,106,703 total compiled basic blocks, **870,844 blocks (78.7%)** were redundant recompilations of code already compiled by another core.

---

### 2.2 Top Cause #2: Synchronous File I/O (RomFS / NCA Storage Reads)
* **Total Time:** **10,009.4 ms** across 150 hitches (and 5,166.4 ms across the 40 severe hitches).
* **Code Producing It:** `src/core/hle/service/filesystem/fsp/fs_i_storage.cpp:60` in `IStorage::Read()`.
* **Underlying Mechanism:**  
  When the guest game requests data from RomFS or NCA partitions (via `fsp-srv` IPC), `IStorage::Read()` synchronously calls `backend->Read(out_bytes.data(), length, offset)` which delegates down to Win32 file read routines (`ReadFile`) against the uncompressed or NCA container file on the host storage drive. The file read throttle (`FileThrottle`) was disabled/0 ms in this log (`EDEN_NX2_READ_THROTTLE=0`), meaning the game was not artificially delayed. Instead, raw synchronous I/O operations blocked the calling thread.
* **Correlated Log Evidence:**  
  During area loads, the game loads large asset bundles (audio sequences, sound banks, level geometry, high-res textures):
  - At `t = 378.6s`, file reads took **745.9 ms** across 99 individual read calls (worst single read 23.9 ms), stretching the frame to **831.6 ms**.
  - At `t = 377.8s`, file reads took **313.4 ms** (24 calls, worst 23.0 ms).
  - At `t = 382.0s`, file reads took **287.5 ms** (49 calls, worst 13.8 ms).
  - At `t = 382.4s`, a single file read took **142.8 ms**, creating a 367.0 ms stutter.
  Because Switch IPC handling in HLE dispatches these commands synchronously on the thread servicing the request, any disk read latency directly stalls the guest core, delaying synchronization with the GPU front/present threads.

---

### 2.3 Top Cause #3: GPU Split Full Drains (Semaphore Acquires & Fence Releases)
* **Total Time:** **3,099.5 ms** across 223 hitches (and 1,261.4 ms across the 40 severe hitches). Single worst event: **336.0 ms**!
* **Code Producing It:** `src/video_core/engines/puller.cpp:826, 850` in `Puller::AcquireSemaphore()` and `src/video_core/gpu_split.cpp:398, 887` (`GpuSplit::Drain` at `DrainSite::FenceRelease` and `FenceWriters`).
* **Underlying Mechanism:**  
  Dekubi's split GPU architecture (`GpuSplit`) separates pushbuffer parsing (Front thread) from Vulkan command encoding and submission (Back thread). When the pushbuffer encounters semaphore acquire commands, `Puller::AcquireSemaphore()` must determine if the acquire condition is satisfied. While greater-or-equal acquires can pass optimistically without a drain (via PR #949), **equal (`==`) and masked (`&`) acquire modes cannot safely inspect the current memory value** because subsequent queued work on the back thread could modify the word. Consequently, `Puller::AcquireSemaphore` conservatively calls `split.Drain(DrainSite::FenceRelease)`, halting the front thread and waiting for the Vulkan back thread and host GPU to completely drain to idle.
* **Correlated Log Evidence:**  
  - At `t = 458.4s`, a single full drain stalled for **336.0 ms** (total frame hitch **525.1 ms**), accompanied by `busiest threads: CPUCore_4 438+16`.
  - At `t = 382.0s`, full drains consumed **295.6 ms** across 57 drain events (worst single drain **185.5 ms**).
  - At `t = 511.1s`, full drains consumed **179.7 ms** across 37 drain events (worst single drain **91.5 ms**).
  - Drains occur in **223 out of 224 hitches** (99.6%). In Ocarina of Time, the game engine repeatedly issues equal/mask semaphore polls (over 85,000 equal/mask acquires per 10 seconds), causing frequent catastrophic pipelines flushes.

---

### 2.4 Additional Contributing Causes: ZeroTrim & Host Memory Operations
- **Zero-Page Passes (ZeroTrim):** `src/core/device_memory.cpp:101-103`. At `t = 47.2s`, a single zero-page pass took **2,706.3 ms**! During trimming, the `ZeroTrim` thread took `placeholder_mutex` repeatedly. At `t = 46.9s`, a `host map` call was stalled for **389.2 ms** waiting on this mutex while `ZeroTrim` was active.
- **Host Map/Protect/Unmap:** At `t = 458.4s`, 1,366 calls to `VirtualProtect` altered permissions across **643 MiB** of guest memory, taking 14.0 ms, while page faults surged past 12,500.

---

## 3. Evaluation of In-Progress Fixes (#2104 / #2105) and Actionable Proposals

### 3.1 Impact of Upstream PR #2104 and #2105 on These Hitches
* **PR #2104:** *vulkan: skip unbuilt Switch 2 compute dispatches whose outputs the GPU already wrote* (bounded 8 ms wait for compute with safe fallback).
* **PR #2105:** *settings: don't wait for compiling shaders by default (async shaders on, Bounded Switch 2 waits)*.

#### Diagnosis Assessment:
**PR #2104 and #2105 will remove 0 ms (0.0%) of the 21.6 seconds of hitches observed in this playtest log.**

**Why:**
1. **No Compute Waits Occurred:** The playtest log was searched for pipeline stalls (`Compute dispatch waited`, `waited for pipeline`, `slow pipeline`). There were **0 occurrences** in the entire 9.5-minute log.
2. **Async Shaders Was Already Enabled:** The log shows `Renderer.use_asynchronous_shaders: true` was already configured.
3. **Shader Precompilation Was Warm:** At boot, `vk_pipeline_cache.cpp` completed background precompilation of **1,523 cached pipelines in 6.7 seconds** before 3D gameplay began.
4. **Vulkan Worker Was Not the Bottleneck:** `VulkanWorker` appeared in the busiest thread list in only **7 of the 40 severe hitches**, and always with trivial CPU times (16–31 ms), while CPU guest cores and FS threads dominated with hundreds of milliseconds.

While PR #2104 and #2105 are essential fixes for cold shader caches and heavy compute dispatches (such as Bananza or un-cached OoT water compute), they do not touch the actual bottlenecks in this v1.1.5 playtest.

---

### 3.2 Actionable Proposals for Remaining Bottlenecks

To eliminate the hitches observed in this log, Claude should port/implement the following targeted solutions:

```
+---------------------------------------------------------------------------------------------------+
| Bottleneck                 | Primary PR / Implementation Target        | Expected Hitch Reduction |
+---------------------------------------------------------------------------------------------------+
| 1. Duplicate CPU JIT       | PR #2101 (Shared Dynarmic Code Cache)     | ~10.9s of 100ms hitches  |
| 2. Synchronous File I/O    | Memory-Mapped RomFS / Prefetch in Storage | ~5.2s of 100ms hitches   |
| 3. Equal/Mask GPU Drains   | PR #2143 (Settled-Word Semaphore Acquire) | ~1.3s of 100ms hitches   |
| 4. ZeroTrim Lock Stalls    | PR #2156 (Batched Zero-Page Run Lookups)  | ~0.8s of 100ms hitches   |
+---------------------------------------------------------------------------------------------------+
```

---

#### Proposal 1: Shared Dynarmic Code Cache across Cores (Addresses Cause #1)
* **Status:** Open draft in upstream Lichii — **PR #2101** (*dynarmic: one x64 A64 code cache shared by a process's cores*, port of Tasa's series).
* **Files:** `src/core/arm/dynarmic/arm_dynarmic_64.cpp`, `src/dynarmic/src/dynarmic/backend/x64/a64_interface.cpp`, `src/core/hle/kernel/k_process.cpp`.
* **Functions:** `KProcess::Initialize`, `A64Interface::GetBlock`, `A64Interface::Emit`.
* **Idea:**  
  Replace per-core Dynarmic code caches with a single process-wide shared x64 code cache for all 64-bit guest cores. Emitted x64 code reads core-specific pointers (callbacks, TPIDR, exclusive monitor slots) via context registers instead of baking in constant immediates.
* **Gain:** Eliminates all 870,844 duplicate compile events. Removes up to **14,853.3 ms** of CPU compilation time across hitches and eliminates the 100% CPU spikes across `CPUCore_0..5` during area loads.
* **Risk & Mitigation:** Disjoint code locality on SMT threads could reduce instruction cache locality by 2–3% in steady state. PR #2101 resolves this by ensuring `GetBlock` probes the JIT's own local fast dispatch table before acquiring the shared cache lock.

---

#### Proposal 2: Asynchronous Prefetch / Memory-Mapped RomFS Storage (Addresses Cause #2)
* **Status:** Needs new implementation.
* **Files:** `src/core/hle/service/filesystem/fsp/fs_i_storage.cpp`, `src/core/file_sys/vfs/vfs_offset.cpp`, `src/core/file_sys/vfs/vfs_real.cpp`.
* **Functions:** `Service::FileSystem::IStorage::Read`, `FileSys::RealVfsFile::Read`.
* **Idea:**  
  1. For host file-backed RomFS storage on Windows, replace `ReadFile()` with a memory-mapped file (`CreateFileMapping` / `MapViewOfFile`) or read-ahead chunk caching. When the guest calls `IStorage::Read`, data is copied directly from clean page cache memory with `std::memcpy` rather than issuing synchronous filesystem I/O calls.
  2. For large reads (>64 KiB) during area transitions, dispatch asynchronous readahead on background worker threads before blocking the guest FS thread.
* **Gain:** Reduces up to **10,009.4 ms** of synchronous I/O wait time during loading clusters (Cluster 1, Cluster 5, Cluster 13).
* **Risk & Mitigation:** Address space reservation on 32-bit systems is irrelevant (Dekubi is 64-bit only). Memory mapping large NCA archives does not consume physical RAM until pages are touched, and Windows automatically discards clean mapped pages under memory pressure.

---

#### Proposal 3: Pass Equal and Mask Semaphore Acquires on Settled Words (Addresses Cause #3)
* **Status:** Open upstream — **PR #2143** (*video_core: pass equal and mask semaphore acquires on what their word settles at, without draining the split*).
* **Files:** `src/video_core/engines/puller.cpp`, `src/video_core/gpu_split.cpp`, `src/video_core/gpu_split.h`.
* **Functions:** `Puller::AcquireSemaphore`, `GpuSplit::SettledWordAt`.
* **Idea:**  
  Instead of immediately forcing a full split drain whenever `mode == 1` (equal) or `mode == 3` (mask), compute the "settled" value of the target semaphore address (verifying whether queued work on the back thread contains any writes to that address). If the settled value already satisfies the condition, pass the acquire immediately without stalling the front thread or issuing `split.Drain(FenceRelease)`.
* **Gain:** Eliminates over **85,000 unnecessary drains per 10 seconds** in Ocarina of Time. Eliminates the 336 ms single-frame freezes and saves **3,099.5 ms** of GPU pipeline stalls.
* **Risk & Mitigation:** Prematurely passing on a word that is about to be overwritten by an in-flight shader store. PR #2143 safely handles this: if any shader store is in-flight or if an unnoted release exists, it falls back to the exact current behavior and drains.

---

#### Proposal 4: Batched Backing Lookups in ZeroTrim (Addresses ZeroTrim & Host Map/Protect)
* **Status:** Open upstream — **PR #2156** (*common: look up the zero-page pass's view backing once per run, not once per page*).
* **Files:** `src/common/host_memory.cpp`.
* **Functions:** `HostMemory::TrimZeroPages`, `HostMemory::Impl::FindBackingRuns`.
* **Idea:**  
  Instead of acquiring `placeholder_mutex` once for every single 4 KiB page in a multi-gigabyte memory scan (over 1,000,000 lock acquisitions), acquire `placeholder_mutex` once per contiguous run (up to 2 MiB / 512 pages). Furthermore, suspend the `ZeroTrim` thread while active high-priority frame rendering is occurring.
* **Gain:** Prevents `HostMap` and `HostProtect` from stalling for hundreds of milliseconds behind the background trimming thread (e.g., the 389.2 ms stall at t=46.9s).
* **Risk & Mitigation:** Very low risk; lock contention is drastically lowered while trimming behavior remains identical.

---

## 4. Summary for Claude

1. **Top Stutter Causes in 1.1.5:**
   - **#1 Duplicate CPU JIT Recompilation:** 14.85s total (870,844 duplicate compiles across cores, pinning all 6 cores).
   - **#2 Synchronous RomFS File Reads:** 10.01s total (blocking guest threads during area loads).
   - **#3 GPU Semaphore Full Drains:** 3.10s total (equal/mask semaphore acquires forcing full pipeline stalls up to 336 ms).
2. **Verdict on #2104 & #2105:**
   - They fix shader/compute pipeline waits when shaders are uncompiled, but in this warm playtest log, **0 compute pipeline waits occurred**. They will not reduce these 1.1.5 hitches.
3. **Recommended Implementation Priority for Claude:**
   - **Immediate win:** Port **PR #2143** to eliminate the 3.1s of GPU equal/mask acquire full drains.
   - **High impact:** Port **PR #2101** (Shared Dynarmic Code Cache) to eliminate 14.85s of duplicate multi-core JIT stalls.
   - **Area load fix:** Implement memory-mapped/asynchronous read caching in `fs_i_storage.cpp` to eliminate 10.0s of synchronous file read stalls.
   - **Lock fix:** Port **PR #2156** to prevent ZeroTrim from blocking `HostMap` and `HostProtect`.
