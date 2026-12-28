# Lichii upstream port survey (zortos293/Lichii build 316, 400 merged PRs)

Method: read all 400 titles, opened about 150 PR bodies and about 170 diffs, then searched `src/` for the identifiers, env vars and comments each PR adds. "no" means those identifiers are absent from Dekubi. "unverified" means I did not find a distinctive identifier to test and did not read the Dekubi code path. Dekubi's own work (precompiled recipe, async translate, device tier) overlaps some PRs, so check the code path before porting each one.

Coordinator update, marked done: PR 1485 (descriptor arrays, dark water grid) is fully ported. The ROG Ally memory crash is confirmed fixed by the 3 GB texture cache ceiling in the Ally tier. That ceiling is Dekubi's own fix, not a Lichii PR. The related Lichii PRs below (1766, 1870 group, 1335) remain useful as defence in depth.

## Summary

Counts (table rows, some rows group several PRs): P1 = 13, P2 = 40, P3 = 14. Already in Dekubi or not needed (listed at the bottom) = 12.

Top 10 to port first:
1. 1807, with follow-ups 1848 and 1757 (and 1853, 1681): per-access global-memory routing. Shrinks compute shaders, which is the best lead on the 6 s Zora River compute compile. Also fixes OoT compile hangs on Intel and Xid hangs on NVIDIA.
2. 1870, 1963, 1931, 1997: staging and guest buffer out-of-memory no longer aborts the GPU thread.
3. 1766: a render target with no memory no longer binds a null view. This is a ROG Ally Z1E crash (512 MB carve-out).
4. 1335: AMD memory overallocation extension. Out-of-VRAM on 8 GB AMD cards in OoT was the most common session end upstream.
5. 1890: do not scale images past device limits. Fixes OoT Castle Town device loss at 1.5x and 2x on AMD.
6. 1218: lock cycle that froze OoT ocarina warps silently.
7. 2012: native mesh draws ignore vertex input in pipeline keys. Fixes freezes of up to 1 s when an effect first appears.
8. 1155: descriptor pool flush cap 1 MiB to 4 MiB. OoT's pool is 1,058,176 bytes, so misses translated on the GPU thread.
9. Texture cache set 1860, 1845, 1991, 1731, 1686. Port these as a set, and port 1435 only together with them (see notes).
10. GPU command thread series 1441, 1585, 1586, 1518, 1520, 1641 (from #1161 and the EGLA-146 levers). This targets the 27 ms to 16 ms goal.

## P1

| PR | Title | Why it matters for Dekubi | Already in Dekubi? | Files | Difficulty |
|---|---|---|---|---|---|
| 1807 | shader: route each native global access among its own candidate buffers (OoT ANV compile hang) | Shrinks OoT compute shaders. The Zora River 6 s compile is a new SPIR-V with plain global-memory pointers, and routing every access over all buffers is what makes it large. Offline results: hangs became 9 s, and 36 s became 4.7 s. | no (`global_memory_routes`, `route_base`, `GlobalMemoryFunctions` absent) | global_memory_to_storage_buffer_pass.cpp, program.h, spirv_emit_context.cpp/.h, emit_spirv_memory.cpp, emit_spirv_atomic.cpp, tests | large |
| 1848 | shader: route every global access among all buffers when the buffer is selected (NVIDIA OoT Xid 109) | Regression fix on top of 1807. Port it with 1807 so NVIDIA does not hang. | no (needs 1807) | spirv_emit_context.cpp, tests | small |
| 1853 | shader: route a predicated pointer table's accesses among its own buffer (OoT mesh compile time on Intel) | Cuts 12.7 s from the slowest OoT mesh pipeline on Intel. Needs 1807. | partial (`AllowsPhi` exists in the pass, the table-holder pruning is unverified) | global_memory_to_storage_buffer_pass.cpp | medium |
| 1870 | vulkan: degrade instead of aborting when a staging buffer has no memory | A 128 MiB staging buffer abort on an 8 GB iGPU. Matches the Ally and 8 GB RAM targets. | no (`ReleaseMemory`, `TryCreateBuffer` absent) | vk_staging_buffer_pool.*, vulkan_memory_allocator.*, 5 more | medium |
| 1963 | vulkan: free staging memory and retry when a guest buffer has none | Follow-up to 1870 for guest buffers on a full shared heap. | no | vk_staging_buffer_pool.*, buffer_cache runtime | medium |
| 1931 | vulkan: retry aligned buffers outside the memory budget instead of aborting | Aligned sparse buffers still threw on out-of-memory. Dekubi's allocator has one retry path for plain buffers only (vulkan_memory_allocator.cpp:469, unverified for aligned). | partial | vulkan_memory_allocator.cpp | small |
| 1997 | vulkan: don't submit mid-draw when a staging buffer has no memory | Correctness fix for 1870's recovery. Port with 1870. | no | vk_staging_buffer_pool.cpp | small |
| 1766 | texture_cache: leave out a render target that got no memory instead of binding the null view | The ROG Ally Z1E crash (512 MB UMA, `vkCreateFramebuffer` with a null attachment). | unverified (no distinctive identifier, `NULL_IMAGE_VIEW_ID` is used in many places) | texture_cache.h | small |
| 1335 | vulkan: allow device memory overallocation on AMD drivers | AMD gives no system-memory backup heap to device-local allocations unless `VK_AMD_memory_overallocation_behavior` is on. This was the top upstream session ender (8 GB AMD cards, OoT). | no (`VK_AMD_memory_overallocation_behavior` absent) | vulkan_device.cpp/.h | small |
| 1890 | texture_cache: don't scale images past the device's image and framebuffer limits | OoT's 12288x12288 D16 shadow map loses the device on AMD at 1.5x and 2x. | no (`ScaledImageFits` absent) | texture_cache.h, texture_cache_base.h, vk_texture_cache.*, vulkan_device.h | small |
| 1218 | nx2: call the GPU memory registry and address space listeners outside their locks | Fixes a permanent silent guest freeze on OoT ocarina warps (three-thread lock cycle). | no (`FlushThisThread`, `active_notifications` absent) | nx2 gpu memory registry and address space, 6 files | medium |
| 2012 | vk_pipeline_cache: native mesh draws ignore the vertex input their keys carry | OoT freezes up to 1 s when an effect first appears (Deku Tree eye, ladder, shield). Stale vertex attribute registers split the pipeline keys. | no (`MeshVertexInputs` absent) | vk_pipeline_cache.cpp and 5 more | medium |
| 1155 | video_core: flush texture descriptor pools up to 4 MiB for stage translation on workers | OoT's pool is 1,058,176 bytes, over the old 1 MiB cap, so cache misses translated on the GPU thread while the game waited. | unverified (cap identifiers not found, check the flush cap) | 3 files in video_core | small |

## P2

| PR | Title | Why it matters for Dekubi | Already in Dekubi? | Files | Difficulty |
|---|---|---|---|---|---|
| 1860 | texture_cache: keep recent images under the lowest budget read lately | Stops VRAM budget thrash when Windows moves the budget (RTX 5070 Ti OoT at 2x). Only useful together with 1435. | no (`RetentionBudget` absent) | texture_cache.h and 3 more | medium |
| 1845 | texture_cache: collect bad-overlap images at the mode's age | OoT render targets overlap every frame. With 1435 they filled 16.8 GB. Follows 1435. | no | texture_cache.h | small |
| 1991 | texture_cache: raise an integrated GPU's retention floor with its thresholds | The iGPU fix for 1435, relevant to the Ally. | no (`MinEvictionAge` absent) | texture_cache.h | small |
| 1435 | texture_cache: keep images used in the last 150 frames until the device runs short | Big fps win on 10 GB and larger cards. Dekubi still evicts at 10, 25 and 50 frames. Risk on 4 GB VRAM and Ally, so port only with 1845, 1860, 1991 and 1439 and test the Ally. | no (`EvictionAge`, `retention_limit` absent) | texture_cache.h, eviction_age.h and 4 more | medium |
| 1439 | texture_cache: apply EDEN_NX2_TC_MIN_AGE only while the device has room | Stale env override caused an RX 9060 XT OoT crash. Dekubi applies the override unconditionally (texture_cache.h:263). | no | texture_cache.h, eviction_age.h | small |
| 1731 | texture_cache: skip non-evictable images in Collect and drain VMA blocks on old-age eviction | Collector spent its iterations on ASTC images it could not delete, so memory was never freed. Dekubi has `CostlyLoad` handling in `Cleanup` (line 282) and `num_iterations` is decremented before the check. | no (`CanEvict` absent) | texture_cache.h | small |
| 1686 | texture_cache: answer device-local memory that VMA places in host memory | RTX 4050 laptop in Castle Town spilled 290 to 420 MiB for minutes (50 fps to 20). A discrete 4 GB GPU hits this. | no (`NoteHostPlacement` absent) | texture_cache.h and 4 more | medium |
| 1823 | vulkan: decode large ASTC arrays in batches on integrated GPUs | OoT's 1365x1365 90-layer ASTC array needs two 890 MiB decode images, which froze an iGPU laptop. Dekubi has `EDEN_NX2_ASTC_ARRAY_MIB` but not the iGPU batching. | partial | vk_texture_cache.cpp | small |
| 1581 | device_memory: hint uploaded guest memory cold only when the host is short of RAM | Cold hints drop pages from the working set and refault on re-upload. Trade-off on the Ally, where RAM is short, so A/B it. | no | device_memory.cpp, memory_detect.* and 3 more | small |
| 1580 | common, core: the zero-page pass reads less, waits out bulk mapping, backs off to 5 minutes | The pass stalled guest map and unmap by 10 to 14 ms and linked to 84 to 126 ms hitches. Dekubi has `TrimZeroPages`. | no (`MappedBytes` absent) | host_memory.*, 1 more | small |
| 1451 | core: a failed zero-page trim pass no longer ends the emulator when Windows runs out of commit | `bad_alloc` in the trim thread ended OoT sessions silently on commit-limited hosts, a crash risk on 8 GB PCs. | unverified (`TrimZeroPages` exists, catch not checked) | host_memory.cpp | small |
| 1334 | vulkan: keep graphics pipelines up to a RAM limit instead of 9000 frames | Revisited-area stutter. Dekubi removed its fixed eviction limits (0beb374), so check the default before porting. | partial (`EvictUnusedPipelines` still exists) | vk_pipeline_cache.*, device settings | medium |
| 1337 | vulkan: build evicted graphics pipelines again from kept SPIR-V | Rebuild of an evicted pipeline costs about 8.5 ms less. Depends on 1334. | no (`kept_stages` absent) | vk_pipeline_cache.*, vk_graphics_pipeline.* and 4 more | large |
| 1803 | vulkan: wait at Loading Shaders for the last two sessions' pipelines | Bounds the AMD first-boot wait (322 s median). Dekubi has its own precompile recipe, so only the scheduling ideas apply. | no (`OlderUsedPipelinesWait` absent) | vk_pipeline_cache.cpp and 5 more | large |
| 1621 | video_core: a boot prebuild backlog doesn't outrank runtime pipeline builds | A prebuild backlog made game-driven builds wait. | no (`background_aging` absent) | shader job scheduler | small |
| 1619 | vulkan: the background prebuild builds every skipped cached pipeline, newest first | Skipped records were translated on the GPU thread at first draw. | no | vk_pipeline_cache.cpp and 15 more | large |
| 1685 | vulkan: skip the end-of-load driver cache save where reads race builds | Intel crash avoidance. | no | vk_pipeline_cache.cpp | small |
| 1838 | vulkan: save the driver pipeline cache at the end of the load on Intel Windows again | Intel Arc cold rebuilds at 0.3 to 15 s per pipeline. | no | vk_pipeline_cache.* and 3 more | small |
| 1407 | shader cache v2: keep what a session used of the pipeline binaries on AMD | AMD stores about 17,000 pipelines in the binary store, and compaction dropped a third. Dekubi has the 1406 store but not this. | no (`DriverBlobStore` absent) | 4 files | medium |
| 1742 | shader_recompiler: keep compute barriers on Intel Windows while the workgroup's branches agree | Intel Windows barrier demotion broke shared-memory shaders. | no (`EmitVotedBarrier` absent) | 18 files | large |
| 1677 | shader: demote only divergent barriers on Intel, keep uniform ones | Intel ANV device loss in loading compute shaders. | no (`DemoteBarriers` absent) | 8 files | medium |
| 1218 follow-ups 1413 | nx2: never wait on kernel locks on the GPU thread for sparse blocks | GPU back thread deadlock with a guest core and the front. | no | 7 files | medium |
| 1459 | buffer_cache: clear a deleted buffer from every channel's bindings | Stale buffer binding in other channels, seen in OoT. | no (the test fixture identifier is absent, so likely no) | buffer_cache.h | small |
| 1573 | shader_cache: look the stages up again after a removal freed programs | Use after free in `GetGraphicsEnvironments`. | no (`removal_serial` absent) | shader_cache.* | small |
| 1441 | video_core: write constant buffer data through the bound buffer and keep unwritten uniform buffers across draws | About 6 ms per frame of GPU back thread in MKW, and the same draw path in OoT. | no | 14 files | large |
| 1585 | video_core: send the split front's 3D state writes to the back as register blocks | Fewer ring entries between front and back. | no (`IsFastDrawParameter` absent) | 6 files | large |
| 1586 | video_core: back micro-cuts from forks and a dirty-memory page-crossing fix | Vertex input cache, lock skips, and a dirty-memory fix. | no | 18 files | large |
| 1641 | video_core: reuse draw state on the sole GPU scheduler thread | Delta draws on the single scheduler thread. | no (`CanReuseDrawState` absent) | 10 files | medium |
| 1518 | buffer_cache: change page protection after dropping the lock on guest writes | The back thread waited on VirtualProtect before every draw (OoT Kokiri water does thousands a second). | no | 6 files | medium |
| 1520 | dma_pusher: reuse command list copies and copy them again off the front at resumes | Pooled submit-time copies of command lists. | no (`CommandWordsPool` absent) | 6 files | medium |
| 1515, 1516 | query_cache and report/fence cost cuts (from #1161) | Cheaper reports and fences on the back thread. | no | 7 and 9 files | medium |
| 1795 | buffer_cache: keep early read-back downloads for pages the guest reads every few frames | OoT guest threads read compute results back every frame. | unverified | buffer_cache.* | small |
| 1733 | core_timing: wait in hardware just before one-shot events, with an adaptive margin | Fixes 58.7 fps against 60 from late guest timers. | no | 10 files | medium |
| 1373, 1376 | kernel and gpu_thread: wait in hardware before idling a core, wake suspended channels | Removes spinning that used about 0.8 of a host core. Matters on a 6 to 8 core Ally. | no (`WaitForFlag` absent) | 8 and 16 files | large |
| 1327 | dynarmic: plain loads for LDAR, LDAPR and LDAXR, no barrier for DMB LD/ST on x86 | Acquire loads cost a `lock xadd` each. | no | 4 files | medium |
| 1517 | dynarmic: RegAlloc tracks slots in bitmasks instead of scanning all 102 | JIT compile time. | no | 4 files | small |
| 1245 | vulkan: one command and one pair of barriers for a run of in-order uploads | Fewer upload commands and barriers (from the OoT perf series #805). | no | 5 files | medium |
| 1793 | Ocarina: clothes and hair sway at real speed with FPS Unlock above 60 fps | Dekubi ships FPS patches. Related 1745, 1743, 1679, 1663, 1660, 1180 fix other speed-dependent counters. Not individually checked. | no (`CLOTH_DT_CALL_A` absent) | patch_manager.cpp and 2 more | medium |
| 1744 | video_core: keep Ocarina FSR jitter off AMD's truncated viewport edges | Edge ripple with FSR on AMD proprietary. Only needed if Dekubi keeps the FSR jitter path. | no | 3 files | small |
| 1812, 1809, 1796, 1452, 1906 | vulkan: staging and submit correctness fixes | Rare corruption or hang fixes (mid-draw submits, query read spin, ASTC to BC staging reuse). | no | 1 to 5 files each | small |

## P3

| PR | Title | Why it matters for Dekubi | Already in Dekubi? | Files | Difficulty |
|---|---|---|---|---|---|
| 1938 | vulkan: end the process on device loss instead of throwing into std::terminate | Clean exit with a flushed log. | unverified (device loss strings exist) | vk_master_semaphore.cpp and 6 more | small |
| 1694 | vulkan: keep HMMA off cooperative matrices on NVIDIA Turing | OoT AA speckles with the game AA on Turing. | no (`turing_matrices` absent) | vulkan_device.cpp | small |
| 1672 | video_core: sanitize NaN/Inf and clamp the Ocarina DLSS colour input | Black squares with the NVIDIA DLSS replacement. | no | 4 files | small |
| 1875, 1995, 1871, 1778, 1941 | Ocarina "No sharpening" and upscale pass recognition | Only if Dekubi adds the No sharpening mode (no `FindOcarinaUpscalePass`, no such option found). | no | 3 to 7 files each | medium |
| 1659 | video_core: track Ocarina camera from the guest buffer binding | Water Temple FSR4 fallback. | no (`DecodeOcarinaCamera` absent) | 5 files | small |
| 1901 | nx2_gsv: stub 903, the video finalize OoT sends after its intro movie | A missing command after the intro, seen on Android. | no | 1 file | small |
| 1181 | shader: shadow high registers of SHF with a uniform shift amount | Two OoT mesh programs were rejected and their draws skipped. | unverified (SHF code exists) | 2 files | small |
| 1914 | shader: bound texture arrays indexed by a found bit to 32 elements | Fire Emblem only, the mechanism is general. | no | 2 files | small |
| 1915 | video_core: put z = w sky draws exactly on the far plane | MK8D on AMD. | no | 13 files | medium |
| 1466 | vulkan: two AMD fixes (geometry output limits, sparse block size) | Mario Tennis Fever on AMD. | no | 4 files | small |
| 1847 | audio: stop baking the UI volume into the sink at boot | Silent game if booted at volume 0. | no | audio files | small |
| 1936, 1298 | audio: Null sink real time, sysmix headroom | Not OoT. | no | audio files | small |
| 1203 | vulkan: read the mesh grid size on RADV before 26.2.5 | Not needed while Dekubi keeps mesh shaders off on AMD. | no | 5 files | small |
| 1582..1553 renames, 1486 | Lichii-only renames, and the 1486 list-fed macro change | 1486 is absent from Dekubi (`AnalyzeEffects`), so its OoT white flashing revert 1651 needs no port. | n/a | n/a | n/a |

## Already in Dekubi (or not needed)

| PR | Title | Evidence |
|---|---|---|
| 1485 | OoT light-table shadow maps through descriptor arrays | Ported (coordinator update, commit 408d7a3). |
| 1313 | Texture Pool x2 patch | `NO_TEXTURE_POOL_X2`, `BuiltinPatchRecord` at 0xC2A36C in patch_manager.cpp. |
| 1868 and the #1314 parts | padded depth target, superseded images, unscaled shadow | `Lichii1314Switches` in texture_cache.h. |
| 1210 | collector thresholds within the host's commit | `GetSystemCommitRoom` in memory_detect.cpp and texture_cache.h:658. |
| 1196 | ADPCM nibble step sign | `get_step` in decode.cpp already gives 0..7 then -8..-1. |
| 1732, 1937 | mesh compute fallback on AMD | vulkan_device.cpp:1755 disables mesh shaders on all AMD drivers in Automatic mode, plus a Mesh Shaders setting. |
| 1789, 1479 | write and read traps skip cache locks | `page_filter` and `Nx2MayBeGpuWritten` present. |
| 1246, 1329 | dispatch barrier in own command, skip empty FlushCommands | Dispatch comment and `pending_native_work` present in vk_rasterizer.cpp (partial for 1329, `CountSkippedFlush` absent). |
| 1406, 1653, 1620 | AMD pipeline binary store, RADV own cache, warm stamp | `pipeline_binary`, `DriverCachesPipelines`, `WarmStamp` present in vk_pipeline_cache.cpp. |
| 1957, 1780 | thread termination outside scheduler lock, Windows Protect | `FinishTermination` and `placeholder_mutex` present (1780 trylock variant unverified). |
| CompositeExtractU32x3/x4 handle case | bindless handles | Ported earlier. |
| ROG Ally memory crash | 3 GB texture cache ceiling for the Ally tier | Dekubi's own fix, confirmed by the coordinator. |

## Notes

- Zora River 6 s compute freeze: no merged Lichii PR targets it directly. 1807 (smaller shaders), 1155 (worker translation) and 1619 and 1621 (prebuild order) are the closest. The compile-time evidence in 1807 (ANV hangs of 500 s or more cut to 9 s) matches Dekubi's finding that the live pointer state produces much larger code than the recipe's.
- Area-load stalls: 1334, 1337, 1803 and 1619 (pipeline retention and prebuild), plus 2012 (effect-first-seen freezes).
- GPU command thread performance: 1441, 1585, 1586, 1518, 1520, 1641, 1515, 1516 (the #1161 and EGLA-146 series) and 1373, 1376, 1733 for waiting behaviour. Each is large, and they overlap with Dekubi's split front and back, so port one at a time and measure.
- Row counts in the summary are approximate where one table row groups several PRs.
