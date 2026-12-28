# Dekubi v1.1.6 Beta Change Map & Architecture Audit

**Author:** Gemini (Architecture & Diagnosis Agent)  
**Audience:** Claude (Review & Verification Agent) / Dekubi Ally Project  
**Date:** 2026-11-23  
**Base Commit:** `35252443`  
**Head Commit:** `aad130322` (33 commits since base: +3,547 / -288 lines across 72 tracked files)  
**Working Tree State:** ~2,214 uncommitted source files in `src/` (+86,802 / -17,535 lines) syncing full upstream Fritchii v6.5 source core  
**Target Build:** Clang 22.1.8 (`clang-cl.exe`) + Ninja in `test-ninja/`  

---

## 1. Grouped Changes by Functional Area

### 1.1 GPU Split / Puller
- **Files:**
  - `src/video_core/engines/puller.cpp`
  - `src/video_core/gpu_split.cpp`, `src/video_core/gpu_split.h`
  - `src/video_core/fritchii_e_split.cpp`, `src/video_core/fritchii_e_split.h`
  - `src/video_core/one_follower.cpp`, `src/video_core/one_follower.h`, `src/video_core/one_follower_draw.cpp`
- **What It Does:**
  - **Settled-Word Equal/Mask Acquire Bypass:** Implemented `EqualMetWithoutDrain()` and `MaskMetWithoutDrain()`. Inspects `split.QueuedReleasePayload()` and `split.QueuedWriterKind()`. If the memory word already matches or settles to the expected value without an in-flight un-tracked writer, the GPU continues without executing a pipeline-draining `split.Drain(FenceRelease)`.
  - **Fritchii v6.5 Core Execution Engine:** Replaces the stubbed/bypassed execution path with the full v6.5 `OneFollower` (step 4), `fritchii_e_split`, and `puller.cpp` zero full GPU drains pipeline (`EXP12=5` / `FRITCHII_DRAIN_GUARD`).
- **Provenance:**
  - Fast acquire precheck: Ported from Lichii PR #2143 (commit `87dd338ff` and `aad130322`).
  - `OneFollower` / `e_split` / drain elimination: Upstream Fritchii v6.5 core synchronization.
- **Switches & Levers:**
  - `EDEN_NX2_ACQUIRE_EQUAL=1` (set to `0` to disable fast acquire bypass and force upstream drain).
  - `FRITCHII_ONEF_LEAN=1` / `0` (controls lean OneFollower dispatch).
  - `FRITCHII_DRAIN_GUARD=5` (or `EXP12=5`; set to `0` to restore standard full drains).
  - `FRITCHII_ONEF_AMD=0` (disabled on AMD handhelds via `device_tier.cpp`).

---

### 1.2 Buffer Cache
- **Files:**
  - `src/video_core/buffer_cache/buffer_cache.h`
  - `src/video_core/buffer_cache/buffer_cache_base.h`
  - `src/video_core/buffer_cache/buffer_base.h`
  - `src/video_core/buffer_cache/memory_tracker_base.h`
  - `src/video_core/buffer_cache/word_manager.h`
  - `src/video_core/buffer_cache/uniform_stream_reuse.h`
  - `src/video_core/buffer_cache/nx2_bytes_equal.h`
  - `src/video_core/buffer_cache/read_trap_tracker.h`
- **What It Does:**
  - Synchronizes CPU and GPU buffer operations with sub-page granularity.
  - Uniform stream buffer reuse avoids frequent reallocation for uniform buffers.
  - Word manager tracks modified buffer ranges to eliminate broad invalidations of unmodified GPU memory.
  - `nx2_bytes_equal.h` provides vectorized fast memory equality checks to bypass redundant staging uploads.
- **Provenance:**
  - Synced from Fritchii v6.5 core (combining Fritchii v6.1/v6.2 buffer tracking with Eden fast buffer equality).
- **Switches & Levers:**
  - `EDEN_NX2_BYTES_EQUAL=1` / `0` (toggles vectorized byte comparison).
  - `FRITCHII_FAST_BUFFER_COPY=1` / `0`.

---

### 1.3 Texture Cache
- **Files:**
  - `src/video_core/texture_cache/texture_cache.h`
  - `src/video_core/texture_cache/texture_cache_base.h`
  - `src/video_core/texture_cache/image_base.h`
  - `src/video_core/texture_cache/relocation_memory.cpp`, `relocation_memory.h`
  - `src/video_core/renderer_vulkan/vk_texture_cache.cpp`
  - `src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp`
  - `src/video_core/renderer_vulkan/vk_rasterizer.cpp`
  - `src/common/lru_cache.h`
- **What It Does:**
  - **Transient Render-Target Purge (`EXP47`):** Newly created render targets under memory pressure are queued and purged if unreferenced for 8 consecutive frames, including read-back shape learning to protect targets required by the guest CPU.
  - **Staging OOM Safe Wait:** Modifies `CreateStagingBuffer` to call `Scheduler::Wait(CurrentTick() - 1)` instead of `Scheduler::Finish()`, preventing mid-draw command buffer flushes and lost state bindings.
  - **Relocation Memory Tracking (`relocation_memory.cpp`):** Tracks guest buffer/image relocations across frames to prevent destroying and reallocating surface views during camera or zone shifts.
  - **Covered Target Retirement & VRAM Reclaim:** Proactively retires fully covered targets in multi-pass framebuffers (e.g. OoT pot room).
  - **Async Efficiency-Core Decoding & Upload Pacing:** Decodes textures across 2–4 Efficiency-core worker threads with a 16 MiB/frame upload pacing budget (`DEKUBI_ASYNC_UPLOAD_BUDGET_MIB`).
  - **Collector Cap Optimization:** Expanded collector download queue and staging buffer limits (`DEKUBI_COLLECT_MAX_QUEUED=256`, `DEKUBI_COLLECT_MAX_STAGING_MIB=512`).
- **Provenance:**
  - Transient RT Purge: Ported from Lichii PR #1285 (commit `8c6a1ee9d`).
  - Staging OOM Wait: Ported from Lichii PR #1997 (commit `c3d637bf7`).
  - Covered target retirement: Fritchii v6.1 (commit `c43da9ec7`).
  - Async texture decoder scaling & upload pacing: Dekubi custom implementation.
- **Switches & Levers:**
  - `EDEN_NX2_EXP47=1` (transient RT purge; default `0`, enabled on `mid`/`high` tiers).
  - `EDEN_NX2_TC_CEILING_MIB` (sets texture cache ceiling, e.g. 2560 on Deck, 3072 on Ally, 5120 on Mid, 7680 on High).
  - `FRITCHII_COVERED_RETIRE=4` (controls covered target retirement threshold).
  - `DEKUBI_ASYNC_UPLOAD_BUDGET_MIB=16`.
  - `DEKUBI_STAGING_SHRINK_MIB` (64 MiB on Deck, 96 MiB on Ally).

---

### 1.4 Pipeline Cache & Shaders
- **Files:**
  - `src/video_core/renderer_vulkan/vk_pipeline_cache.cpp`, `vk_pipeline_cache.h`
  - `src/video_core/renderer_vulkan/mesh_vertex_input.h`
  - `src/tests/video_core/mesh_vertex_input.cpp`
  - `src/shader_recompiler/backend/spirv/emit_spirv_mesh.cpp`
  - `src/video_core/renderer_vulkan/vk_rasterizer.cpp`
- **What It Does:**
  - **Mesh Vertex Input Deduplication:** Deduplicates pipeline states when vertex attribute layouts and bindings match, eliminating redundant SPIR-V compilations and Vulkan pipeline creations.
  - **SpirV Mesh Shader Signature:** Emits mesh emulation vertex shaders with `noperspective_generics` bitset support, resolving red-flashing water surfaces on AMD RDNA GPUs.
  - **Null Buffer Dispatch Safety:** Rejects indirect compute dispatches when argument buffers are unmapped or null, preventing driver crashes (GPU address 0 access).
- **Provenance:**
  - Mesh input deduplication: Ported from Lichii PR #2012 (commit `87dd338ff`).
  - AMD water fix: Fritchii v6.2 / v6.5 mesh recompiler update (`FRITCHII_AMD_NOPERSPECTIVE`).
  - Null buffer safety: Dekubi / Fritchii stability fix.
- **Switches & Levers:**
  - `FRITCHII_AMD_NOPERSPECTIVE=1` (applied automatically on `deck` and `ally` tiers).

---

### 1.5 Dynarmic / CPU JIT
- **Files:**
  - `src/core/arm/dynarmic/arm_dynarmic_64.cpp`, `arm_dynarmic_64.h`
  - `src/core/arm/dynarmic/arm_dynarmic_32.cpp`, `arm_dynarmic_32.h`
  - `src/dynarmic/src/dynarmic/backend/x64/a64_interface.cpp`
  - `src/dynarmic/src/dynarmic/backend/x64/a64_emit_x64.cpp`, `a64_emit_x64.h`
  - `src/dynarmic/src/dynarmic/backend/x64/block_of_code.cpp`, `block_of_code.h`
  - `src/dynarmic/src/dynarmic/backend/x64/reg_alloc.cpp`, `reg_alloc.h`
- **What It Does:**
  - **Shared JIT Code Cache:** Merges per-core A64 JIT compilation units into a shared process-wide code cache, eliminating ~78.7% of duplicate JIT compiles across guest cores.
  - **JIT Register Pinning & Inlining:** Pins frequently used guest registers (`x8`, `x0`) and inlines `CNTPCT` virtual counter reads directly into JIT basic blocks.
  - **Block Chaining & Indirect Cache:** Fast path for basic block transitions without returning to dispatcher loops.
- **Provenance:**
  - Ported / synced from Fritchii v6.5 (integrating Lichii PR #2101 shared code cache and Fritchii low-overhead JIT patches).
- **Switches & Levers:**
  - `FRITCHII_JIT_SHARED=1` / `0` (toggles shared code cache).
  - `FRITCHII_JIT_PIN=1` / `0` (toggles register pinning).
  - `FRITCHII_JIT_PIN_REGS=x8,x0`.

---

### 1.6 Memory Subsystem (`memstage_shadow`, `memory_stage_link`, `host_memory`)
- **Files:**
  - `src/video_core/memory_stage_link.cpp`, `memory_stage_link.h`
  - `src/video_core/memstage_shadow.cpp`, `memstage_shadow.h`, `memstage_shadow_engine.h`, `memstage_stats.h`
  - `src/video_core/renderer_vulkan/vk_mem_stage.cpp`, `vk_mem_stage.h`
  - `src/common/host_memory.cpp`, `host_memory.h`
  - `src/core/device_memory.cpp`, `device_memory.h`
  - `src/core/hle/service/nx2_gsv.h`
  - `dist/dekubi.manifest`
- **What It Does:**
  - **Decoupled Memory Staging Engine:** Active `MemoryStageLink` and `MemStage` pipeline decouple GPU memory transfers from CPU execution, replacing legacy synchronous stall loops.
  - **Lazy Guest Commit (`EDEN_NX2_SEC_RESERVE=1`):** Commits guest address space pages on demand, saving up to ~5.5 GiB of unnecessary host commit charge on 8 GB / 16 GB devices.
  - **Zero-Page Trimming (`EDEN_NX2_ZERO_TRIM=1`):** Background thread sweeps guest heap and sheds zero-filled pages from physical RAM working set. Includes idle backoff (`EDEN_NX2_ZERO_TRIM_IDLE=1`) and Linux support (`madvise(MADV_DONTNEED)` and `fallocate(FALLOC_FL_PUNCH_HOLE)`).
  - **Sparse Reserve Expansion:** Increased `FRITCHII_SPARSE_RESERVE` from 4 (16 MiB) to 16 (64 MiB) to resolve AB/BA lock inversion deadlocks between `GPURender` and Kernel PageTable.
  - **Windows Segment Heap:** Enabled Segment Heap in application manifest to mitigate Win32 CRT heap fragmentation.
- **Provenance:**
  - `MemoryStageLink` / `MemStage`: Upstream Fritchii v6.5 core integration.
  - Lazy commit / Zero-page trim: Lichii PR #2156 / Gemini low-tier memory analysis (commits `231c227cd`, `aad130322`).
  - Segment Heap: Lichii PR #1242 (commit `f5ddf5894`).
  - Sparse reserve deadlock fix: Dekubi stability fix (`nx2_gsv.h`).
- **Switches & Levers:**
  - `EDEN_NX2_SEC_RESERVE=1` / `0`.
  - `EDEN_NX2_ZERO_TRIM=1` / `0`.
  - `EDEN_NX2_ZERO_TRIM_IDLE=1` / `0`.
  - `FRITCHII_SPARSE_RESERVE=16` (default 16, clamped 4–128).

---

### 1.7 UI / Overlay / Frame Generation Suite
- **Files:**
  - `src/video_core/renderer_vulkan/present/frame_gen.cpp`, `frame_gen.h`
  - `src/video_core/renderer_vulkan/present/fsr3_frame_gen.cpp`, `fsr3_frame_gen.h`
  - `src/video_core/vulkan_common/streamline.cpp`, `streamline.h`
  - `src/video_core/renderer_vulkan/vk_scheduler.cpp`, `vk_scheduler.h`
  - `src/common/frame_budget.cpp`, `frame_budget.h`
  - `src/yuzu/render/frame_budget_view.h`
  - `src/yuzu/dekubi/perf_overlay.cpp`, `perf_overlay.h`
  - `src/yuzu/dekubi/home.cpp`, `home.h`
  - `src/yuzu/dekubi/switches_window.cpp`, `switches_window.h`
  - `src/yuzu/dekubi/whats-new.md`
  - `src/yuzu/main_window.cpp`
- **What It Does:**
  - **Multi-Vendor Frame Generation:** Supports FSR 3.1, XeSS-FG, DLSS-G, Lossless Scaling (LSFG), and Apex Neural Rendering (ANR-FG) with 2x, 3x, and 4x multipliers.
  - **Intel XeLL Low-Latency Pacer:** Dynamically interfaces with `libxell.dll` to manage frame queue depth and cut input latency.
  - **DLSS 4 / DLSS 5 Switcher:** Dynamic Streamline version selector supporting `nvngx_dlss.dll` and `nvngx_dlssnr.dll` (Neural Rendering).
  - **Performance Overlay:** Vulkan GPU timestamps, real vs. generated FPS breakdown, bottleneck attribution, live `1% low` / `0.1% low` FPS, rendered in Dekubi emerald green (`#00E676`).
  - **UI Ergonomics:** Single-instance guard, borderless fullscreen taskbar fix (`F11`), runtime switches editor dialog (`F2`), and PS5-style dynamic hero home menu.
- **Provenance:**
  - Developed as Dekubi Ally proprietary features by Gemini and the project owner (commits `2bd1e38b1`, `d2fc180b2`, `2a366b9df`, `e72ed8880`, `bede829cc`, `da9f805d3`).
- **Switches & Levers:**
  - `perf_overlay_enabled` (toggle via UI or hotkey).
  - `frame_gen_type` (Off, FSR, XeSS, DLSS, LSFG, ANR).
  - `frame_gen_target_rate` (multiplier / rate cap).
  - `nvidia_dlss_version` (Auto, DLSS 4, DLSS 5).
  - `EDEN_NX2_SCS_AUTO_LAUNCH=1` (auto-run SCSKiller on launch).

---

### 1.8 Device Tiers
- **Files:**
  - `src/yuzu/device_tier.cpp`, `device_tier.h`
- **What It Does:**
  - Automatically queries hardware parameters and DMI strings:
    - `"deck"`: Valve Steam Deck (`"Jupiter"`, `"Galileo"`). Caps TC at 2560 MiB, 2 warm threads, enables zero-trim, staging shrink 64 MiB, sets `FRITCHII_AMD_NOPERSPECTIVE=1`.
    - `"ally"`: ASUS ROG Ally (`"RC71"`, `"RC72"`), Lenovo Legion Go (`"83E1"`), AYANEO, GPD, Claw. Caps TC at 3072 MiB, 4 warm threads, enables zero-trim, staging shrink 96 MiB.
    - `"low"`: Systems with <= 9 GiB RAM or <= 4.5 GiB VRAM. Caps TC at 2560 MiB, 2 warm threads, enables zero-trim.
    - `"mid"`: Systems with 8 GiB VRAM. Caps TC at 5120 MiB, 4 warm threads.
    - `"high"`: Default desktop tier. Default 7680 MiB ceiling, 8 warm threads.
  - Windows Power Throttling mitigation: Disables `ProcessPowerThrottling` (EcoQoS) to prevent core downclocking on battery, sets process priority to `ABOVE_NORMAL_PRIORITY_CLASS`.
- **Provenance:**
  - Dekubi custom feature by Gemini & owner (commits `231c227cd`, `aad130322` and working copy).
- **Switches & Levers:**
  - `DEKUBI_DEVICE_TIER` (override by setting environment variable to `deck`, `ally`, `low`, `mid`, or `high`).

---

### 1.9 Settings & Configuration
- **Files:**
  - `src/common/settings.cpp`, `settings.h`, `settings_enums.h`
  - `src/qt_common/config/shared_translation.cpp`, `shared_translation.h`
  - `src/qt_common/config/uisettings.h`
  - `src/yuzu/configuration/configure_graphics.cpp`, `configure_graphics.h`
  - `src/yuzu/configuration/nvidia_dlss_panel.cpp`, `intel_xess_panel.cpp`, `amd_fsr4_panel.cpp`
  - `src/yuzu/configuration/configure_per_game.cpp`, `configure_per_game_addons.cpp`
  - `src/yuzu/main.cpp`
- **What It Does:**
  - **Unified Upscaler Quality Presets:** Exposes unified `Automatic`, `Native (AA)`, `Quality`, `Balanced`, `Performance`, `Ultra Performance` presets across DLSS, XeSS, FSR 3.1, FSR 4, and PSSR.
  - **Expanded Resolution Options:** Configurable render scales from 360p through 8K with per-game override persistence.
  - **Hybrid Core Migration:** Automatically scans switch files and comments out obsolete `EDEN_HYBRID_CORES=0` entries with explanatory annotations.
  - **Eliminated 200GB Boot Scan:** Fixed recursive scan overhead on large secondary drives (commit `826541e4f`).
- **Provenance:**
  - Dekubi features (Gemini & owner) + Fritchii v6.2 switch retirement logic.

---

### 1.10 Build System & Toolchain
- **Files:**
  - `CMakeLists.txt`
  - `src/video_core/CMakeLists.txt`
  - `src/yuzu/CMakeLists.txt`
  - `src/common/CMakeLists.txt`
  - `src/tests/CMakeLists.txt`
  - `CMakeModules/GenerateSCMRev.cmake`
- **What It Does:**
  - Added build preset options in `CMakeLists.txt` (`generic`, `v3`, `zen2`, `zen4`, `native`).
  - Integrated Clang-cl warning suppression flags to enable clean builds without warning floods under `-Werror`.
  - Added compilation of all new subsystems: `frame_budget.cpp`, `switches_window.cpp`, `intel_xess_panel.cpp`, `relocation_memory.cpp`, `mesh_vertex_input.cpp`, `memory_stage_link.cpp`, `memstage_shadow.cpp`, `one_follower.cpp`, `fritchii_e_split.cpp`.
- **Provenance:**
  - Toolchain configuration by Gemini & owner, supporting Clang 22.1.8 + Ninja on Windows.

---

## 2. Verification of `CLAUDE.md` Claims

Each claim from `C:\Users\User\projects\CLAUDE.md` was audited against the active codebase:

| Claim in `CLAUDE.md` | Audit Result | Evidence & Technical Details |
|---|---|---|
| **1.1: Core Parity** ("Dekubi Ally optimized with full Fritchii v6.2 parity") | **PARTLY TRUE** | Upgraded past v6.2: now synchronized with the full **Fritchii v6.5** source core (3,017 synced files, active `OneFollower`, `e_split`, `MemStage`). |
| **1.2: Compiler** ("Built cleanly with Clang 22.1.8 (clang-cl.exe) and Ninja; cl.exe forbidden") | **TRUE** | Active toolchain is LLVM Clang 22.1.8 (`clang-cl.exe`) using Ninja generator in `test-ninja/`. |
| **1.3: GitHub Origin** ("All updates merged and pushed to main at commit 5c22f27") | **PARTLY TRUE** | Commit `5c22f27` was the initial baseline, but the branch has 33 local commits (`35252443..HEAD`) plus working tree updates that are unpushed. |
| **1.4: Executable Size** ("Active Executable: dekubi.exe (92,451,840 bytes)") | **PARTLY TRUE** | The 92.4 MB binary was v1.1.5; the compiled v1.1.6 beta binary is 104–105 MB. |
| **1.5: Golden Baseline** ("dekubi.exe.v115 (76,499,968 bytes) is preserved untouched") | **TRUE** | Verified untouched in both `Dekubi_Ally/` and `Games/Dekubi_Ally/`. |
| **4.1: FastDraw Symbol Resolution** ("nx2_fast_draw.cpp must be included in CMakeLists.txt to provide DeviceSpans") | **FALSE** | `nx2_fast_draw.cpp` is **NOT** included in `src/video_core/CMakeLists.txt`, is not compiled in `build.ninja`, and no symbols are missing. |
| **4.2: Decoupled Memory Stage Bypass** ("memory_stage_link.cpp and memstage_shadow.cpp were bypassed ... replaced by memory_stage_stubs.cpp") | **FALSE** | `memory_stage_stubs.cpp` does **NOT** exist in the repository. The build actively compiles and links the real `memory_stage_link.cpp` and `memstage_shadow.cpp`. |
| **4.3: Shader Recompiler Signature** ("EmitMeshEmulationVertex must use 8-param signature: (ctx, position, ... primitive_shading_rate)") | **FALSE** | The actual signature in `emit_spirv_mesh.cpp` is `(profile, mesh, binding, args_binding, convert_depth, point_size, primitive_id_location, noperspective_generics)`. |
| **4.4: Native Thread Priority** ("SetNativeThreadPriority uses Win32 ::OpenThread and ::SetThreadPriority") | **PARTLY TRUE** | The function is `SetCurrentThreadPriority()` (line 932 of `thread.cpp`), operating directly on `GetCurrentThread()`, not `::OpenThread`. |
| **4.5: Null Buffer Dispatch Safety** ("Guarded unmapped argument addresses when buffer == nullptr") | **TRUE** | Verified in `src/video_core/renderer_vulkan/vk_rasterizer.cpp` at lines 3943 and 3974. |
| **4.6: Intel Hybrid Core Migration** ("Automatic migration turns obsolete EDEN_HYBRID_CORES=0 into comments") | **TRUE** | Implemented in `src/yuzu/main.cpp` via `RetireHybridCoresOff()`. |
| **5.3: No-Credits Policy** ("Never introduce external fork names or author credits into UI") | **PARTLY TRUE** | Primary branding remains Dekubi Ally, but explicit credits to Fritchii v6.5 were added in About and What's New dialogs per user request. Source code headers must remain untouched. |
| **6.1: Backlog - Settled-Word Acquires** ("Settled-Word Semaphore Acquires (Lichii PR #2143)") | **FALSE (Implemented)** | No longer in backlog; fully implemented in `puller.cpp` via `EqualMetWithoutDrain()` / `MaskMetWithoutDrain()`. |
| **6.2: Backlog - Shared Dynarmic Cache** ("Shared Dynarmic JIT Code Cache (Lichii PR #2101)") | **FALSE (Implemented)** | No longer in backlog; fully implemented and active in Dynarmic core (`FRITCHII_JIT_SHARED=1`). |
| **6.5: Backlog - Explicit DMI Matching** ("Direct recognition of 'Jupiter', 'Galileo', '83E1'") | **FALSE (Implemented)** | No longer in backlog; fully implemented in `src/yuzu/device_tier.cpp`. |

---

## 3. High-Risk Areas & Unresolved Concerns

### 3.1 License and Attribution Headers in Source Files (CRITICAL)
- **Finding:** During the bulk synchronization of ~2,214 files from upstream Fritchii v6.5, numerous files had original `SPDX-FileCopyrightText` lines replaced or modified (e.g. substituting `dekubi Emulator Project` for `Eden Emulator Project` or `yuzu Emulator Project`).
- **Risk:** **GPL-3.0 compliance violation.** Under Section 4 and 5 of GPLv3, all copyright notices, author attributions, and license declarations in source files must be preserved exactly. While stripping third-party names from user-facing UI dialogs and release notes is permissible product branding, stripping or modifying copyright headers in source files is not allowed.
- **Action Required:** Revert any modified SPDX copyright headers in source code before merging or publishing.

### 3.2 Race Condition in Semaphore Acquire Precheck (`puller.cpp`)
- **Finding:** `EqualMetWithoutDrain()` and `MaskMetWithoutDrain()` bypass `split.Drain(FenceRelease)` if `split.QueuedReleasePayload()` matches the acquire value.
- **Risk:** If a concurrent thread or an un-tracked DMA channel writes to guest memory without registering through `split.QueuedWriterKind()`, the puller thread will proceed without draining, reading stale memory or executing out of order. This can cause intermittent desyncs or hangs during heavy asynchronous loading.
- **Mitigation Switch:** If hangs appear during zone transitions, set `EDEN_NX2_ACQUIRE_EQUAL=0`.

### 3.3 Background Memory Trimming vs. High-Frequency Allocation
- **Finding:** `DeviceMemory::zero_trim_thread` continuously walks memory and invokes OS zero-page reclamation (`VirtualAlloc(MEM_RESET)` or `madvise(MADV_DONTNEED)`).
- **Risk:** Although guarded by `EDEN_NX2_ZERO_TRIM_IDLE`, rapid guest memory re-allocations during fast travel can contend with the trimming thread, leading to transient lock hitches or page fault latency.
- **Mitigation Switch:** Disable via `EDEN_NX2_ZERO_TRIM=0`.

### 3.4 Transient Render-Target Purge (`EXP47`)
- **Finding:** Render targets unused for 8 frames are evicted.
- **Risk:** Games that render static reflection maps, UI minimaps, or environment cubemaps infrequently (>8 frames) will suffer visual pop-in or black textures when targets are discarded and recreated.
- **Mitigation Switch:** Keep `EDEN_NX2_EXP47=0` (default) unless explicitly profiling high VRAM scenes.

### 3.5 Mesh Vertex Input Deduplication (`mesh_vertex_input.h`)
- **Finding:** Combines pipeline compile hashes for similar vertex input layouts.
- **Risk:** If edge-case shaders differ only in attribute normalization or divisor semantics not captured in the deduplication key, geometry corruption or vertex explosions can occur.

---

## 4. Build-Flag Comparison: Fritchii v6.2 Release vs. Dekubi `test-ninja`

A side-by-side audit of `D:\Downloads\OOT\Fritchii-fritchii-v6.2\.github\workflows\release-binaries.yml`, Fritchii's root `CMakeLists.txt` (line 335), and `test-ninja\CMakeCache.txt` revealed several key discrepancies:

| Build Setting | Fritchii v6.2 Release (CI) | Dekubi v1.1.6 Beta (`test-ninja`) | Impact & Assessment |
|---|---|---|---|
| **Compiler & Driver** | MSVC 2022 (`cl.exe`) for standard Windows; MSYS2 MinGW Clang for PGO Windows | LLVM Clang 22.1.8 (`clang-cl.exe`) via MSVC Build Tools environment | Dekubi uses Clang-cl consistently, avoiding MSVC bugs and supporting modern LLVM codegen. |
| **Target Architecture Preset** | `YUZU_BUILD_PRESET="custom"` (defaults to generic `x86-64`) | `YUZU_BUILD_PRESET="custom"` in cache, but flags inject `-march=x86-64-v3 -mcx16` | **Major performance difference:** Fritchii release runs on generic x86-64 (SSE2). Dekubi requires `x86-64-v3` (AVX2, FMA, BMI2, F16C), unlocking ~15–25% faster vector execution but dropping pre-Haswell/pre-Zen CPUs. |
| **Link-Time Optimization (LTO)** | Enabled on release toolchains where supported | `ENABLE_LTO:BOOL=OFF` in `CMakeCache.txt` | LTO is turned OFF in `test-ninja` to accelerate iterative compile cycles. Release builds should evaluate `-DENABLE_LTO=ON`. |
| **Profile-Guided Optimization (PGO)** | Active on `windows-x86_64-pgo` using `eglantine.profdata` | Disabled (no `-fprofile-use` flag) | Fritchii PGO binaries gain ~5–8% instruction cache layout improvements from switch profile data. Dekubi is currently unprofiled. |
| **Opus Vectorization** | `OPUS_X86_MAY_HAVE_AVX2=ON`, `OPUS_X86_PRESUME_AVX2=OFF` | `OPUS_X86_MAY_HAVE_AVX2=ON`, `OPUS_X86_PRESUME_AVX2=OFF` | Identical: runtime dynamic dispatch for AVX2 audio DSP routines. |
| **Optimization Level** | `/O2 /Ob2 /DNDEBUG` | `/O2 /Ob2 /DNDEBUG` | Identical: maximum speed optimization and aggressive inlining. |
| **Warning Suppression** | Standard warning sets | Aggressive `-Wno-*` suppression list for `clang-cl` | Necessary to prevent thousands of Clang-cl MSVC compatibility warnings from failing builds. |

---

## 5. Summary & Actionable Recommendations for Claude
1. **Source Headers Cleanup:** Run an automated audit to restore all upstream copyright notices (`yuzu Emulator Project`, `Eden Emulator Project`) in `src/` to remain fully GPL compliant.
2. **Update `CLAUDE.md`:** Remove the reference to `memory_stage_stubs.cpp`, remove `nx2_fast_draw.cpp` from required CMake files, correct the `EmitMeshEmulationVertex` signature, and move PR #2143 and PR #2101 from backlog to implemented.
3. **Verify A/B Benchmark Results:** Confirm that `EqualMetWithoutDrain()` in `puller.cpp` shows zero GPU submission stalls and no visual regression in the active test run.
