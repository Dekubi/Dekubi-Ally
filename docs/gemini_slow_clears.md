# Kakariko Village Slow-Clear Analysis & Fix Proposal

**Author:** Gemini 3.8 Flash  
**Target:** Dekubi (`C:\Users\User\projects\Fritchii`, Ocarina of Time `0400486024DEC000`)  
**Context:** Kakariko Village at night shows ~10 "Slow clear" events per second in `vk_rasterizer.cpp`, costing 300–1,500 µs each and repeatedly recreating render targets (128x128, 640x360, 1280x720, 2560x1440).

---

## 1. Executive Summary

At Kakariko Village (especially at night when dynamic lighting and moving actors are present), the GPU back thread spends substantial time executing slow clears. The log shows lines such as:
```text
Slow clear 1378 us (flush work 0 us, render targets 1375 us): rt0 0x8132378000 1280x720 fmt 0xca, zeta 0x819cd6a000 on fmt 0xa, surface 0x3c, layers 1
Slow clear texture cache: 2 joins, 2 created (0 pooled), 0 relocated, 0 retired, 0 deleted, 50 overlaps walked (50 bad), 7680 KiB uploaded; framebuffers 1 created, 0 removed, 0 scanned, 369 in the map; 2231 images; walk 4 us, create 195 us, upload 979 us, delete 0 us, framebuffers 2 us
```
And for 128x128 / 2560x1440 / 640x360:
```text
Slow clear 330 us (flush work 0 us, render targets 327 us): rt0 0x813106b000 2560x1440 fmt 0xe0, zeta 0x819aba7000 on fmt 0xa, surface 0x3c, layers 1
Slow clear texture cache: 1 joins, 1 created (0 pooled), 0 relocated, 0 retired, 0 deleted, 13 overlaps walked (13 bad), 0 KiB uploaded; framebuffers 1 created, 0 removed, 0 scanned, 371 in the map; 2233 images; walk 1 us, create 202 us, upload 0 us, delete 0 us, framebuffers 2 us
```

### The Three Core Bottlenecks Identified:
1. **Dynamic Address Drift & Overlap Accumulation:** Ocarina of Time uses a bump allocator in guest VRAM for transient per-frame targets. In each frame, target addresses drift by offsets like 180–350 KiB. `FindImage` fails because `candidate_addr != image.gpu_addr`, forcing `InsertImage` -> `JoinImages`. In `JoinImages`, the previous 10–50 dead frames' images are walked as "bad overlaps" (accumulating past 2,200 active images in the cache).
2. **Permanent Shape Lockout in EXP43 Relocation Guard:** EXP43 was designed to relocate drifted render targets in-place (0 us create, 0 us upload). However, `CheckCrossFrameUse` permanently sets `shape.guard |= reason` for the **entire resolution and format shape** session-wide if any image of that shape was ever sampled across a frame boundary (e.g. for tonemapping, motion blur, or UI). Once guarded, all future targets of that shape are forbidden from relocating (`shape.guard != 0`).
3. **Empty Vulkan Image Pool (EXP42):** The log consistently reports `(0 pooled)` because:
   - Images are **never deleted or retired** during the clear (0 retired, 0 deleted), so their `VkImage` handles are never released to `TextureCacheRuntime::image_pool`.
   - Small targets (128x128 RGBA8 = 64 KiB) are hardcoded below `MinPooledBytes = 256 KiB` in `Image::ReleaseToPool()`, making them completely ineligible for pooling even when deleted.
   - Large targets (1280x720, 2560x1440) receive dedicated memory allocations (VMA block 0), which are rejected by default unless `EXP42 >= 2`.
4. **False Guest Memory Uploads During Color-Only Clears:** In clears specifying `surface 0x3c` (clears RGBA on RT0, but Z=0), `UpdateRenderTargets(true)` also prepares the bound `zeta` (depth buffer). Because depth was not cleared (`surface.Z == 0`), `ClearOverwritesWhole` returns false (`"depth: not the bound target or no Z"`). Consequently, `JoinImages` falls back to `RefreshContents`, uploading **7,680 KiB (7.5 MiB)** of uninitialized guest memory over PCIe synchronously on the GPU thread, wasting ~1 ms per event.

---

## 2. Slow-Clear Execution Path in Code

### A. Rasterizer Entry: [vk_rasterizer.cpp](file:///C:/Users/User/projects/Fritchii/src/video_core/renderer_vulkan/vk_rasterizer.cpp#L2054-L2137)
1. `RasterizerVulkan::Clear(u32 layer_count)` enters zone `Profile::Zone::Clear`.
2. Measures elapsed time starting at `clear_start`. Calls `FlushWork()` and `gpu_memory->FlushCaching()`.
3. Acquires `texture_cache.mutex`, resets stats with `texture_cache.ResetRenderTargetStats()`, and invokes `texture_cache.UpdateRenderTargets(true)` at line 2134.
4. If elapsed time exceeds 300 µs, a `SCOPE_EXIT` handler logs the slow clear line and texture cache breakdown.

### B. Target Lookup: [texture_cache.h](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache.h#L1728-L1847)
1. `TextureCache<P>::UpdateRenderTargets(bool is_clear)` sets `clearing_render_targets = is_clear` via RAII `ClearingScope`.
2. When render targets are dirty (`flags[Dirty::RenderTargets]` is true):
   - Calls `RescaleRenderTargets()` (line 1786).
   - Loops over `NUM_RT`: if `Dirty::ColorBuffer0 + index` is set, calls `BindRenderTarget(&color_buffer_id, FindColorBuffer(index))` (line 1660).
   - If `Dirty::ZetaBuffer` is set, calls `BindRenderTarget(&render_targets.depth_buffer_id, FindDepthBuffer())` (line 1667).
3. `FindColorBuffer` and `FindDepthBuffer` invoke `FindRenderTargetView(info, gpu_addr)` (lines 4579, 4603).
4. `FindRenderTargetView` calls `FindOrInsertImage(info, gpu_addr)` (line 4620).

### C. Image Search & Insertion: [texture_cache.h](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache.h#L3364-L4050)
1. `FindOrInsertImage` calls `FindImage(info, gpu_addr, options)` (line 3364).
2. In `FindImage` (line 3373):
   - Iterates candidate images in CPU page range via `ForEachImageInRegion`.
   - Calls `IsSubresource(...)` -> `FindSubresource(...)` -> `existing_image.TryFindBase(candidate_addr)`.
   - For a single-level 2D image, `TryFindBase` checks whether `candidate_addr == existing_image.gpu_addr`.
   - **Condition for failure:** Because the guest bump allocator offset shifted, `gpu_addr != existing_image.gpu_addr`. `TryFindBase` returns `std::nullopt`. `FindImage` returns `ImageId{}`.
3. `FindOrInsertImage` falls through to `InsertImage(info, gpu_addr, options)` (line 3369).
4. `InsertImage` calls `JoinImages(storage_info, gpu_addr, *cpu_addr)` (line 3768).

### D. Overlap Classification in `JoinImages`: [texture_cache.h](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache.h#L3897-L3989)
1. In `JoinImages`, `ForEachImageInRegion` checks all existing images overlapping the memory range:
   ```cpp
   if (new_info.type == ImageType::e2D && overlap.info.type == ImageType::e2D &&
       new_info.resources.levels == 1 && overlap.info.resources.levels == 1 &&
       new_info.resources.layers == 1 && overlap.info.resources.layers == 1 &&
       new_info.layer_stride == overlap.info.layer_stride && gpu_addr != overlap.gpu_addr) {
       const u64 distance = gpu_addr > overlap.gpu_addr ? gpu_addr - overlap.gpu_addr : overlap.gpu_addr - gpu_addr;
       const u64 limit = new_info.layer_stride != 0 ? new_info.layer_stride : size_bytes;
       if (distance < limit && distance < size_bytes && distance < overlap.guest_size_bytes) {
           join_bad_overlap_ids.push_back(overlap_id);
           return;
       }
   }
   ```
2. The distance between the new image and previous images in the bump pool is within `size_bytes`. Thus, every prior frame's uncollected target in that range is pushed into `join_bad_overlap_ids` (`overlaps walked (50 bad)`).

---

## 3. Why Each Clear Creates a New Image (The Failure Cascade)

```mermaid
flowchart TD
    A["RasterizerVulkan::Clear()"] --> B["UpdateRenderTargets(true)"]
    B --> C["RescaleRenderTargets()"]
    C --> D["FindColorBuffer() & FindDepthBuffer()"]
    D --> E["FindImage(info, gpu_addr)"]
    E -->|Address drifted: TryFindBase fails| F["FindImage returns null"]
    F --> G["JoinImages()"]
    G --> H["Walk overlapping pages: 50 bad overlaps"]
    H --> I{"EXP43 Relocation Check"}
    I -->|shape.guard != 0 sticky lockout| J["Relocation Rejected"]
    I -->|surface.Z == 0 on depth target| J
    J --> K["slot_images.insert() (NEW IMAGE)"]
    K --> L{"FromPool()?"}
    L -->|Old images never deleted| M["image_pool is empty: 0 pooled"]
    L -->|128x128 < 256 KiB MinPooledBytes| M
    K --> N{"ClearOverwritesWhole()?"}
    N -->|surface.Z == 0 on bound depth| O["RefreshContents(): Upload 7.5 MB PCIe"]
    N -->|Color RT passes| P["clear_skip: Layout transition only"]
    O --> Q["Slow clear: 1,300+ us"]
    P --> R["Slow clear: 300-400 us (Vulkan alloc churn)"]
```

### Why Relocation (EXP43) Does Not Fire:
At lines 4042–4056:
```cpp
if (clearing_render_targets && !join_bad_overlap_ids.empty() && join_copies_to_do.empty() &&
    join_left_aliased_ids.empty() && join_right_aliased_ids.empty() &&
    join_ignore_textures.empty()) {
    if (const ImageId old_id = RelocationCandidate(new_info, gpu_addr, cpu_addr);
        old_id && overwritten_by_clear()) {
        RelocationShape& shape = relocation_shapes[RelocationShapeKey(new_info)];
        if (shape.guard != 0 || relocation_guarded_addresses.contains(gpu_addr) ||
            relocation_guarded_addresses.contains(old_gpu_addr)) {
            ++relocation_guarded;
        } else {
            // Relocate old_id in place
        }
    }
}
```
1. **The Sticky Shape Guard:** In `CheckCrossFrameUse` ([texture_cache_base.h:770](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache_base.h#L770)), whenever an image with `RelocationShaped` is sampled or modified across frames (`last_write_frame != RenderFrame()`), `NoteRelocationGuard` executes:
   ```cpp
   shape.guard |= reason;
   ```
   This is keyed on `RelocationShapeKey(image.info)` (format + dimensions). In OoT, one 1280x720 target is sampled in frame $N+1$ for tonemapping / UI. This immediately sets `shape.guard |= GuardSampled`. From that point forward, **every 1280x720 render target in the game is permanently barred from relocation**.
2. **`ClearOverwritesWhole` Rejection on Depth:** In lines 3847–3860, depth target relocation requires `surface.Z` to be set. During typical clears, `surface.raw == 0x3c` (only RGBA on RT0). The clear does not clear depth, so `overwritten_by_clear()` returns false with `"depth: not the bound target or no Z"`.
3. **`predecessors == 0` in `RelocationCandidate`:** If any bad overlaps of the same shape were written in the current `RenderFrame()` (`overlap.last_write_frame == render_frame`), line 5363 skips them. If all are in the same frame, `predecessors == 0` and relocation is aborted.

### Why Image Pool (EXP42) Returns 0 Pooled:
1. **Images Are Never Deleted at Clear Time:** `ReleaseToPool()` ([vk_texture_cache.cpp:3160](file:///C:/Users/User/projects/Fritchii/src/video_core/renderer_vulkan/vk_texture_cache.cpp#L3160)) is only invoked via `gpu_sentenced_images.front().image.ReleaseToPool()` inside `TextureCache::TickFrame()` when an image is destroyed by `DeleteImage`. Because the drifted images remain in `slot_images` (growing to >2,240 images), they never get sentenced or released to the pool.
2. **`MinPooledBytes` Cutoff:** Line 3171 defines:
   ```cpp
   constexpr u64 MinPooledBytes = u64{256} << 10; // 256 KiB
   ```
   A 128x128 render target is only $128 \times 128 \times 4 = 64\text{ KiB}$ (or 128 KiB for RGBA16F). Both are smaller than 256 KiB, so `ReleaseToPool()` drops them unconditionally.
3. **Dedicated Allocations (EXP42 < 2):** Line 3183 skips dedicated allocations (`block.block == 0`) when `EXP42 < 2`. Large render targets (1280x720, 2560x1440) allocated by VMA often default to dedicated device allocations, bypassing the pool under the default `EXP42 = 1`.

---

## 4. Evaluation of Upstream Fixes (Lichii & Fritchii)

| Upstream PR | Description | Applies to Kakariko Slow Clears? | Evaluation / Status |
|---|---|---|---|
| **Lichii #1955** (`perf/image-pool`) | Opt-in `EDEN_NX2_IMAGE_POOL=1` Vulkan image recycler on sentenced images | **Partially applies.** Reuses `VkImage` upon destruction, but requires images to be sentenced/deleted first. | Dekubi already has a version of this in EXP42 (`TakePooledImage` / `ReleaseToPool`), but EXP42 is starved because dead targets are not deleted early and small/dedicated targets are filtered out. |
| **Lichii #1285** (`nx2-rt-evict-v2`) | `EvictDeadRenderTargets`: deletes transient render targets unused for 8 frames when over budget | **Strongly applies.** | Prevents the accumulation of 50 bad overlaps in `slot_images`. Once deleted, these images flow into `ReleaseToPool` so subsequent clears hit the pool (`1 pooled`). Note: #1285 has `MinEvictBytes = 1 MiB`, so 128x128 targets need a smaller threshold. |
| **Lichii #1306** (`burst GC`) | Dynamic GC iteration scaling past critical memory (`num_iterations += over / 2_MiB`) | **Applies to OOM protection, not clear latency.** | Prevents crashes when hundreds of images are allocated during asset destruction (e.g. Castle pots), but does not reduce the 300–650 µs cost of steady-state 10/s slow clears. |
| **Lichii #1314** (`superseded images`) | Deletes images whose address ranges are completely covered by newer cleared images | **Already partially ported, but misses bump drift.** | Commit 1 (`IsPaddedSquare`) and Commit 3 (`UnscaledShadowEnabled`) are in Dekubi. Commit 2 (`ClassifySuperseded`) is in `superseded_images.h`, but requires `reached >= image.cpu_addr_end`. When a bump allocator drifts forward, it leaves the first chunk uncovered, so `ClassifySuperseded` returns `None`. |
| **Lichii #836** | `vk::ImageRecycler` for Ocarina of Time | **Superseded by #1955.** | Early prototype of the image pool. |
| **Fritchii #72** | Skip unbuilt pipelines into redrawn targets | **Does not apply to slow clears.** | Targets shader compilation stutter, not texture cache render target recreation. |

---

## 5. Proposed Fixes (Ranked by Expected Gain & Risk)

### Fix 1: Enable EXP42 Pooling for Small & Dedicated Render Targets
- **Target Files:** [src/video_core/renderer_vulkan/vk_texture_cache.cpp](file:///C:/Users/User/projects/Fritchii/src/video_core/renderer_vulkan/vk_texture_cache.cpp#L3171-L3185), [src/video_core/nx2_debug_control.h](file:///C:/Users/User/projects/Fritchii/src/video_core/nx2_debug_control.h#L411)
- **Functions:** `Image::ReleaseToPool()`, `LoadExperiments()`
- **Changes:**
  1. In `Image::ReleaseToPool()`, lower `MinPooledBytes` from `256 KiB` to `32 KiB` (or allow all images where `image_ci.usage & attachment_usage != 0`). This allows 128x128 (64 KiB) targets into the pool.
  2. Set `EXP42 = 2` as default in `LoadExperiments()`. Mode 2 allows dedicated allocations (`block.block == 0`) into the pool, enabling 1280x720 and 2560x1440 targets to be pooled.
- **Expected Gain:** High. Reduces target creation time from ~350 µs to ~10 µs when a pooled `VkImage` is reused (`1 created (1 pooled)`).
- **Risk:** Very Low. `ImagePoolKey` verifies matching format, dimensions, usage, and view formats. Images retrieved from the pool transition from `VK_IMAGE_LAYOUT_UNDEFINED`.
- **In-Game Test:** No graphical regressions; verify `(1 pooled)` in slow-clear logs.

### Fix 2: Skip Guest Memory Upload for Unmodified Depth Targets During Color Clears
- **Target Files:** [src/video_core/texture_cache/texture_cache.h](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache.h#L1797-L1806), [texture_cache.h:4034-4039](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache.h#L4034-L4039)
- **Functions:** `TextureCache<P>::UpdateRenderTargets`, `TextureCache<P>::JoinImages`
- **Changes:**
  1. In `UpdateRenderTargets(bool is_clear)`: Maxwell clear surface `0x3c` clears color only (`use_depth == false`). If a depth buffer is bound but not being cleared (`!clear_depth`), do not trigger an immediate upload if the depth buffer was newly joined and untouched by guest CPU.
  2. In `JoinImages`: When `clearing_render_targets` is true and a new depth target is created whose address was never written by the CPU (or is marked stale/uninitialized), do not invoke `RefreshContents` (uploading 7.5 MB over PCIe) just because `surface.Z == 0`.
- **Expected Gain:** Massive on 1280x720/zeta clears (cuts 979 µs upload time down to 0 µs, saving ~1 ms per clear).
- **Risk:** Low. If depth is not cleared, but also not read by this draw/clear, uploading guest RAM that contains garbage or stale data is pure waste.
- **In-Game Test:** Inspect night scene lighting and depth buffering in Kakariko (ensure no missing shadows or occluder glitches).

### Fix 3: De-escalate Sticky EXP43 Relocation Guard from Shape to Range/Address
- **Target Files:** [src/video_core/texture_cache/texture_cache_base.h](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache_base.h#L768-L779), [src/video_core/texture_cache/texture_cache.h](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache.h#L4053)
- **Functions:** `TextureCacheBase::CheckCrossFrameUse`, `TextureCache<P>::JoinImages`
- **Changes:**
  1. Remove the session-wide sticky `shape.guard |= reason` in `NoteRelocationGuard`.
  2. Keep `relocation_guarded_addresses.contains(gpu_addr)` or guard specific memory allocations / image IDs rather than permanently blacklisting the entire resolution/format tuple.
  3. If a 1280x720 image at `0x8132378000` is cleared whole and has a single bad overlap predecessor that drifted, relocate it in-place (`mode == 3`), updating its GPU virtual address.
- **Expected Gain:** Maximum. Completely eliminates image creation, memory allocation, view creation, and framebuffer registration for drifted targets (0 µs create, 0 joins, 0 new images).
- **Risk:** Medium. If an image relocated in-place was actually meant to be sampled in frame $N+1$, its contents would have moved.
- **In-Game Test:** **Must test with `EDEN_NX2_EXP43=4` (verification mode with tombstones).** Tombstone hits must remain exactly 0. Check mini-map, bloom, motion blur, and night lighting in Kakariko.

### Fix 4: Port Lichii #1285 Transient Render Target Eviction
- **Target Files:** [src/video_core/texture_cache/texture_cache.h](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache.h), [src/video_core/texture_cache/texture_cache_base.h](file:///C:/Users/User/projects/Fritchii/src/video_core/texture_cache/texture_cache_base.h)
- **Functions:** `TextureCache<P>::EvictDeadRenderTargets`, `TextureCache<P>::FindRenderTargetView`
- **Changes:**
  1. Port the `transient_targets` queue from Lichii #1285. Newly created render targets in `FindRenderTargetView` are tagged `TransientTarget` and enqueued.
  2. At frame end in `TickFrame()`, if memory is over `expected_memory` (or image count exceeds threshold), scan `transient_targets`: delete targets unused for 4–8 frames.
  3. Lower `MinEvictBytes` from 1 MiB to 32 KiB so 128x128 targets are also cleaned up.
- **Expected Gain:** High. Reduces the cache from 2,240+ images back down to ~300. Feeds deleted images directly into Fix 1's image pool.
- **Risk:** Low. Targets are verified unused for several frames and marked stale.
- **In-Game Test:** Long play session (30+ minutes) in Kakariko and Castle Town Market to confirm VRAM stability and 0 device loss.

---

## 6. Verification & Implementation Plan

When ready to implement:
1. **Phase 1 (Safe Configuration & Pool Fix):**
   - Apply Fix 1 (lower `MinPooledBytes` to 32 KiB and set `EXP42 = 2`).
   - Re-run Kakariko night log. Check if "created (0 pooled)" becomes "created (1 pooled)" or if create times drop from 350 µs to <20 µs.
2. **Phase 2 (Eliminate 7.5 MB Depth Uploads):**
   - Apply Fix 2.
   - Observe if the "7680 KiB uploaded; upload 979 us" lines disappear from the slow-clear log.
3. **Phase 3 (Relocation De-escalation with Tombstone Verification):**
   - Apply Fix 3 with `EDEN_NX2_EXP43=4`.
   - Run the debug server (`python -I tools/nx2/debug_mcp.py --call '{"method":"status"}'`).
   - Monitor `Relocation tombstones (EXP43=4)` in the log to confirm 0 hits across all camera movements and night scenes.
