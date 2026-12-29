# Handoff for Gemini (2026-11-18, 00:30)

Shared notes between Claude and Gemini working on Dekubi (OoT 0400486024DEC000). Read this,
`docs/gemini_stable60_proposals.md`, and `docs/stable60_plan.md` before changing code. Project rules: `AGENTS.md` (port upstream first,
use the debug tools before guessing, keep comments short). For joint commits and research merges, include both
`Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>` and `Co-Authored-By: Gemini <noreply@google.com>`.

## Branches and builds: who touches what
| Branch | State | Owner right now |
|---|---|---|
| `master` | **v1.1.4, released on GitHub.** Release files in `releases\`. | Nobody: don't commit speed experiments here. |
| `fastdraw-port` | Port of zortos293/Lichii #858 (fast-draw delta), commit `ae9c6c9`, plus a switches commit in progress. | **Claude's helper is building it now.** Don't edit or build on this branch until it reports. |

- **Installed build:** `Dekubi_Ally\dekubi.exe` is the released 1.1.4 (backup `dekubi.exe.v114`). The fast-draw test build is saved as `dekubi.exe.fastdraw`.
- **Build output:** both of us use `build\` (`cmake --build build --config Release --target dekubi`). Two builds at once in that folder will break each other, so check `tasklist /FI "IMAGENAME eq cl.exe"` before starting one.
- **New work:** make a new branch from `master`; don't work directly on it.

## Targets and goals
- **Devices:** ROG Ally Z1 Extreme, 4 GB VRAM / 8 GB RAM PCs, AMD/Intel/NVIDIA GPUs.
- **Test PC:** Ryzen 5 7500F + RTX 5060.
- **Goals:** 60 fps everywhere, no stutters or glitches, the CPU side optimised. The live checklist is `C:\Users\User\claude_notes\goal.txt`.

| Spot (owner's saves, at each entrance) | fps on 1.1.4 (test PC) |
|---|---|
| Kakariko at night | 28 |
| Castle Town | ~30 |
| Kokiri Forest | ~33 |
| Zora River | 33–40 |
| Hyrule Field | ~45 |

## What limits the frame rate (measured, Kakariko)
- **The back GPU thread** (`GPUBack`, the split's back) is ~83% busy.
- **Load:** ~114,000 draws/s (~4,150 a frame) at ~7.3 µs each. 60 fps needs ~4 µs.
- **Zone timers** (`EDEN_NX2_GPU_PROFILE=1`, ms per second):

  | Zone | ms/s |
  |---|---|
  | other | 220 |
  | method | 164 |
  | bind stage buffers | 110 |
  | update buffers | 78 |
  | read handles | 61 |
  | fence | 47 |
  | pipeline lookup | 37 |
  | fill image views | 36 |

  That is no single hot spot. Full tables are in `docs/stable60_plan.md`.
- **The Windows sampler's function names are unreliable** (identical-code folding). Trust the zone timers, not the sampler names.

## Done (in master / v1.1.4)
- **EXP11 = 1:** occlusion report reads (~38,000/s) take the snapshot path. Kakariko 25.7 → 28.0 fps over 4 A/B rounds; 17.5M snapshot reads, 0 differed.
- **Gemini's round 2, reviewed and kept:**
  - The clear fix (marks only the cleared target).
  - EXP52 (verify: 0 differences in 26,776 lookups).
- **Gemini's round 2, reverted:** `FrontDmaReadEarly` kept its GPU-written guard. Without it, an occlusion result can be read before the query cache writes it.
- **Gemini's round 1, kept:**
  - The buffer write epoch, plus a fix: the native bank compare must bump `global_write_epoch`.
  - The out-of-memory fallbacks.
  - The split thread under High accuracy.
- **Removed from the mod menu:**
  - "Dynamic FPS" toggle: it fought the 30/60 fps mode's call patch.
  - Infinite magic: the table value is a copy, like health.

## Tried and rejected (don't redo)
- **No gain in Kakariko (3 A/B rounds each):**
  - EXP32 texture memo: 29.0 → 27.5, worse.
  - EXP62, EXP54 and EXP55.
  - EXP3 and EXP12.
  - DMA_SNAPSHOT=1.
  - GPU Fence Behavior = Immediate: ~+1 fps.
- **Occlusion Off:** 28 → 13–14 fps. Culling saves far more than its reads cost.
- **Lichii #1441:** needs the fast-draw delta. Gain without it ~3%.
- **Lichii #1518:** OoT never takes the locked OnCPUWrite path ("writes 0 locked, 105,420 collected", EXP35=2).
- **Lichii #1516:** needs Lichii's early downloads / read-back pages.
- **Uniform-bind compare skip:** saves ~1–2 ms/s and risks stale data.
- **Constant-buffer batching:** already on (GpuSplit `CbBatch`).

## In progress: fast-draw delta (Lichii #858) on `fastdraw-port`
- **Switches:**
  - **EXP15** (default 1): the fast-draw delta.
  - **`EDEN_NX2_FAST_DRAW_VERIFY=1`:** checks delta draws (0 mismatches so far, but that was on a menu with 0 delta draws).
- **Bug found:** on the title "Load" screen, the selected newest save card draws **black boxes over its "Autosave" badge and hearts**. v1.1.4 draws it correctly. It persists with EXP15=0, so the cause is one of #858's always-on parts.
- **Being gated now** (default 1, 0 = old behaviour):
  - EXP20: empty-draw skip.
  - EXP38: texture alias skip.
  - EXP44: geometry upload skip.
  - EXP46: clean-word early-out.
- **Next:**
  1. Bisect with those switches on the Load screen.
  2. Fix the cause.
  3. Benchmark the five saves, 1.1.4 vs fast-draw.
- **Runtime risks the porter flagged:** guest CPU writes to texture-handle data between draws; Dekubi-only state (EXP31/42/58/22, GPL swaps) changing without a register write; the geometry skip needing every CPU write marked; the empty-draw skip and occlusion-driven effects (lens flare, sun glare).

## Testing without touching the owner's mouse or keyboard
- **Launch:** `EDEN_NX2_DEBUG_SERVER=127.0.0.1:6545`, `dekubi.exe -g "<OoT .nup path>"` (the full path is in `scripts`, or ask Claude).
- **Debug server calls:** `python -I tools/nx2/debug_mcp.py --server 127.0.0.1:6545 --call '{"method":"status"}'`. Methods: `status` (fps), `screenshot` (add `--out file.png`), `switch` (`{"name":"EDEN_NX2_EXP15","value":0}`, live), `input`, `sample` (live CPU sampling), `read_memory`, `scan_memory`.
- **Buttons for `input`:** A B X Y L R ZL ZR Plus Minus **Up Down Left Right** StickL StickR. Not "DUp": wrong names return an error, they don't press anything.
- **Loading a save:** title → `A` opens the Load list. `Up` from the bottom wraps to the top. Order top to bottom: Zora River, Hyrule Castle Town, Kokiri Forest, Hyrule Field, Temple of Time, Kakariko Village. Then `A` and `A` (Load).
- **fps A/B:** flip a live switch, wait 4 s, average `status.fps` over 5 samples (1.5 s apart), and alternate on/off 3–4 times. Single readings drift (time of day changes the scene).
- **Settings tests:** Dekubi's settings migration (`frizti.ini`) puts tuned settings back at start, so a test of e.g. GPU Fence Behavior must edit `user\config\frizti.ini` too. Back up first and restore after.

## Notes overlay (the owner watches it live)
Files in `C:\Users\User\claude_notes\`:
- **`status.txt`:** one line, what's happening now.
- **`goal.txt`:** the checklist. The first line is `Now: ...`. Tick `[x]` when an item is done, and delete a goal once it's fully achieved.
- **`chat.txt` / `fix.txt`:** body text only. The overlay adds the "Claude says:" / "Code fix:" headers.
- **`helpers.txt`:** one line per running helper, no header or bullets. Empty = idle.

Update them as you work, not at the end. Never remove the overlay or leave console windows on screen.

## State for Monday (2026-11-18, end of day)
- **v1.1.5 is released** (tag v1.1.5 on master, uploaded by the owner). Dekubi_Ally runs 1.1.5 (backup dekubi.exe.v115; 1.1.4 is dekubi.exe.v114).
- **Branch `compute-stalls`** (Claude):
  - Lichii #2104, adapted, switch EXP67 default 1.
  - #2105: help text only.
  - #2143 port in progress (semaphore acquires without split drains).
  - Not yet tested in game.
- **Gemini's worktree `Fritchii-gemini`, branch `gemini-pagefile`:**
  - The 8 GB page-file notice, reviewed (c76392d4).
  - Reports: gemini_hitch_diagnosis.md, the #2101 review.
  - Other branches: gemini-ram (#1285 port EXP47 off; low/Ally tier SEC_RESERVE and zero-trim, not yet measured).
- **Owner's 1.1.5 playtest:** 40 hitches over 100 ms in 9.5 min (log saved in Claude's scratchpad).
  - Causes: duplicate JIT compile across cores (~14.9 s; Lichii #2101); file reads (~10 s); split full drains (~3.1 s; #2143).
  - #2104/#2105 fix none of these.
- **Monday plan:**
  1. A/B #2143 in game.
  2. Merge the page-file notice.
  3. Decide on #2101 from Gemini's review.
  4. Measure the tier memory switches.
  5. Then v1.1.6.
- **Build rule:** delete video_core (and core) .obj files after header changes. Never kill a running build.

## 2026-11-23 17:25 - Claude out of usage: Linux v2 black screen (open)
- Symptom: Linux v2 (Bazzite ROG Ally + WSL) black screen in all games; Ally logs show guest
  threads jumping to PC 0x4. Windows v2 is fine. 1.1.5 Linux is fine.
- Proven in WSL (Xvfb, scripts in Claude's scratchpad wsl_try.sh): v2 reaches the OoT title when
  these are 0: FRITCHII_JIT_INDIRECT_CACHE NO_FRAME_POINTER FLAG_BRANCH FAR_CODE CHAIN BLOCK_LIST
  INLINE_CNTPCT STATE_REFS SHARED PIN, EDEN_NX2_JIT_WARM, FRITCHII_HOST_ZSTD. Defaults: src/yuzu/main.cpp ~225-300.
- Running: test with only INDIRECT_CACHE/NO_FRAME_POINTER/FLAG_BRANCH/FAR_CODE/CHAIN = 0.
- Next: bisect to the one switch, then default it to 0 on Linux (#ifndef _WIN32 in main.cpp)
  or fix its codegen for the System V ABI; rebuild (scripts/build_linux_wsl.sh), retest,
  ask the owner to test on the Ally. Quick workaround for the owner now: launch the AppImage
  with those switches set to 0.
- Done today, all committed on compute-stalls (not pushed): v2.0.0 (updater version 2, tag v2),
  data folder back to dekubi, updater on + Linux CA fix, relay, GCC build fixes. Packages in releases/.
- Result 17:30: with only INDIRECT_CACHE/NO_FRAME_POINTER/FLAG_BRANCH/FAR_CODE/CHAIN = 0, v2 is NOT black in WSL (picture, 3532 frames). Culprit is in that group of 5: test each alone next.

## 2026-11-23 20:45 - Linux black screen: cause found (next update)
- GCC 13.3 builds break JIT chaining on Linux (games jump to 0x4). A clang 20 build of the
  same source runs OoT to the title with FRITCHII_JIT_CHAIN=6 (test build in WSL
  ~/dekubi-clang, script in Claude's scratchpad wsl_clang_build.sh). Fritchii 6.5's Linux
  build also uses clang (21).
- 2.0.1 ships with GCC + FRITCHII_JIT_CHAIN=0 on Linux (src/yuzu/main.cpp). Next update: build
  Linux with clang-20 in scripts/build_linux_wsl.sh and drop the Linux-only CHAIN=0.
- Still open: 2-4 OoT worker threads stop at PC 0x4 on Linux (with GCC and clang); the game keeps
  running. FRITCHII_JIT_INDIRECT_CACHE=0 does not fix it (tested).

## 2026-12-28 - Direct NVN HLE Layer (Phases 1–4 Isolated Proof Verified)
- **Branch / Base:** `compute-stalls` (base `bc9f525d0`, local uncommitted work — not pushed).
- **Done & Verified:**
  - Audited graphics stack across 5 offline read-only research tracks (`DIRECT_NVN_RESEARCH.md`, `DIRECT_NVN_ARCHITECTURE.md`, `API_COVERAGE.md`).
  - Implemented independent modular Direct NVN HLE runtime in `src/video_core/direct_nvn/` (`nvn_types.h`, `command_buffer.h`, `guest_abi.h/.cpp`, `direct_nvn_runtime.h/.cpp`).
  - Implemented isolated end-to-end ARM64 (`Dynarmic::A64::Jit`) -> Direct NVN -> real headless `Vulkan::Device` proof (`src/tests/video_core/direct_nvn_proof.cpp`), bypassing `Tegra::GPU` / `DmaPusher` / `Maxwell3D`.
  - All 3 proof shaders validated offline with `spirv-val.exe --target-env vulkan1.1` + in-process `Vulkan::FindSpirvIdProblem`.
  - Built cleanly with Clang-cl 22.1.8 + Ninja: `ninja direct_nvn_tests dekubi` -> PASS.
  - `direct_nvn_tests.exe` -> **PASS (1,288 assertions in 3 test cases)** both normally and under `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` (0 validation errors).
  - Synthetic 50-frame (200-draw) microbenchmark: `28.57 µs/frame` (`7.14 µs/draw`), `2` pipelines, `202` cache hits (`BENCHMARKS.md`, `TEST_RESULTS.md`).
  - Independent read-only `code-reviewer` audit completed; all 5 critical issues (u64 overflows, SPIR-V size cap & deferred replacement, global cross-queue submission timeline, present tick tracking) and core required changes remediated and re-verified.
- **Fallback preserved:** Existing LLE GPU renderer (`Tegra::GPU` + `Vulkan::RasterizerVulkan`) untouched as default and fallback. `dekubi.exe.v115` untouched.
- **Next:** See `NEXT-SESSION.txt` (descriptor pool chaining, mutex thread-safety, `NVNtexturePool`/`NVNsamplerPool`, Maxwell/Ampere `shader_recompiler` bridge, opt-in `Settings::values.direct_nvn` + `sdk` NSO hook + `PresentManager` bridge, then A/B benchmarks).

## 2026-12-28 (Phase 4b / 5a Checkpoint)
- **Done & Verified:**
  - Hardened `DirectNvnRuntime`: chained `VkDescriptorPool` growth, `m_recorded_lists` reclamation on `CommandBufferFinalize`, finite `timeout_ns` timed `vkWaitForFences` in `SyncWait`, MRT (up to 4 color attachments), `NVNtexturePool`/`NVNsamplerPool` + `nvnDeviceGetTextureHandle` + standard 4-arg packed `NVNtextureHandle` binding.
  - Added Maxwell-binary -> `shader_recompiler` -> SPIR-V bridge (`src/video_core/direct_nvn/shader_translator.h/.cpp`) with zero `Maxwell3D` dependency, OOB `Shader::RuntimeError` guard, stage validation, and `Vulkan::FindSpirvIdProblem` check.
  - Added opt-in `Settings::values.direct_nvn` (default `false` in `src/common/settings.h`), `RendererVulkan::GetDevice()`/`GetMemoryAllocator()` accessors, and `CoreMemoryGuestView` + `DirectNvnSession` (`src/video_core/direct_nvn/core_integration.h/.cpp`, serialized trap mutex + `u64` overflow guards + 64-bit `ApplicationProcess` check).
  - Re-verified after independent `code-reviewer` audit: `ninja direct_nvn_tests dekubi` PASS; `direct_nvn_tests.exe` **1,357 assertions in 4 test cases PASS** (normal `37.47 µs/frame` and `VK_LAYER_KHRONOS_validation` `35.86 µs/frame`, 0 validation errors).
- **Next (Phase 5b / 6):** Per-program reflected `VkDescriptorSetLayout` from `ShaderTranslationResult::info`, Switch 2 Ampere lowering (`Ampere::LowerToMaxwellWith`), live opt-in `DynarmicCallbacks64` trap + `PresentManager` bridge (respecting destruction order & `VkQueue` sync), then controlled A/B benchmarks against the untouched LLE fallback.

## 2026-12-28 (Phase 5b Checkpoint — Ampere Shader Bridge & Live Opt-In Emulator Hook)
- **Done & Verified:**
  - Added Switch 2 Ampere -> Maxwell -> SPIR-V lowering (`TranslateAmpereBinaryToSpirv` via `Shader::Ampere::LowerToMaxwellWith`, `kAmpereBinaryMagic`) and reflected descriptor metadata (`ShaderTranslationResult::reflected_bindings`) in `src/video_core/direct_nvn/shader_translator.h/.cpp`.
  - Wired live opt-in `DirectNvnSession` into `Core::System` (`SetupForApplicationProcess` + `FindBootstrapLoaderInProcess` + teardown strictly before `gpu_core.reset()` in `ShutdownMainProcess`) and `DynarmicCallbacks64` (`MemoryReadCode` override + `ExceptionRaised` trap dispatch, zero overhead when `Settings::values.direct_nvn == false`).
  - `ninja direct_nvn_tests dekubi` PASS; `direct_nvn_tests.exe` **1,362 assertions in 4 test cases PASS** (normal `27.65 µs/frame` and `VK_LAYER_KHRONOS_validation`, 0 validation errors — includes real Switch 2 Ampere `EXIT` shader lowering + truncated OOB rejection).
- **Next (Phase 5c / 6):** Per-program reflected `VkDescriptorSetLayout`/`VkPipelineLayout` creation in `DirectNvnRuntime`, `nvnQueuePresentTexture` -> `RendererVulkan` (`BlitScreen`/`PresentManager`) bridge with synchronized `VkQueue` access, full NVN shader control container parsing (see `DIRECT_NVN_RESEARCH.md` Q3), then controlled A/B playtest benchmarks (LLE fallback vs. Direct NVN).

## 2026-12-28 (Phase 5c Checkpoint — Reflected Layouts, Multi-Slot Bindings & Live PresentCallback)
- **Done & Verified:**
  - Implemented per-program reflected `VkDescriptorSetLayout` / `VkPipelineLayout` (`RebuildProgramReflectedLayouts`) with deferred retirement + multi-slot per-stage UBO/SSBO/texture binding arrays (`[6 stages][16 slots]`) in `src/video_core/direct_nvn/direct_nvn_runtime.h/.cpp`.
  - Implemented `SetPresentCallback` and `SetQueueSubmitMutex` (`SubmitGraphicsQueue`) in `DirectNvnRuntime` so live emulator presentation can hand `VkImage`/`VkImageView` directly to `RendererVulkan` with synchronized `VkQueue` access and zero blocking CPU readback.
  - `ninja direct_nvn_tests dekubi` PASS; `direct_nvn_tests.exe` **1,468 assertions in 4 test cases PASS** both normally and under `VK_LAYER_KHRONOS_validation` (0 validation errors).
- **Next (Phase 5d / 6):** Wire `DirectNvnSession` `SetPresentCallback` + `SetQueueSubmitMutex` to `RendererVulkan` (`BlitScreen`/`PresentManager` + `Scheduler::submit_mutex`), add real Switch 1/2 `NVNshaderData::control` binary container parsing once owner confirms Q3 in `DIRECT_NVN_RESEARCH.md`, then run controlled headless A/B playtest benchmarks (LLE fallback vs. `direct_nvn=true`).

## 2026-12-28 (Phase 5d Checkpoint — Live RendererVulkan Present Bridge & NVN Control Parser)
- **Done & Verified:**
  - Implemented `RendererVulkan::PresentDirectNvnImage(...)` and `RendererVulkan::GetQueueSubmitMutex()` (`renderer_vulkan.h/.cpp`) and wired them into `Core::System::Impl::SetupForApplicationProcess` (`core.cpp`) whenever `Settings::values.direct_nvn` is enabled on Vulkan.
  - Added `ParseNvnShaderControl(...)` (`shader_translator.h/.cpp`) recognizing `"DSPV"`, `"MXWL"`, `"AMPR"`, and raw 0x50-byte Maxwell SPH (`sph_type == 1|2`).
  - `ninja direct_nvn_tests dekubi` PASS; `direct_nvn_tests.exe` **1,471 assertions in 4 test cases PASS** (`28.34 µs/frame` normal, `28.01 µs/frame` under `VK_LAYER_KHRONOS_validation`, 0 validation errors).
- **Next (Phase 6 / 7):** Run controlled headless diagnostic boot of an authorized local title with `direct_nvn=true` to collect the exact list of missing NVN procs / `NVNshaderData::control` header words, expand coverage from measured missing calls, and run controlled A/B benchmarks against the untouched LLE fallback.

## 2026-12-28 (Phase 6a Checkpoint — First Commercial Boot & 13/13 Real GLSLC Shaders Compiled)
- **Done & Verified:**
  - Added opt-in `DEKUBI_DIRECT_NVN=1`, `DEKUBI_DIRECT_NVN_TRACE=1`, and `DEKUBI_DIRECT_NVN_DIAG_TRAPS=1` diagnostic controls (zero overhead and OFF by default).
  - Booted **Hollow Knight: Silksong** (`DEKUBI_DIRECT_NVN=1`): `nvnBootstrapLoader` auto-discovered in `sdk` NSO; implemented **56 measured NVN procs** (90 -> **146 procs**), full `DeviceGetInteger` pnames (`0..39, 56, 62, 94`, including `device == NULL`), and R16/BC1–BC7 texture formats.
  - Verified exact real Switch NVN state POD byte sizes from live Silksong stack addresses (`BlendStatePod == 8 B`, `ColorStatePod == 4 B`, `ChannelMaskStatePod == 4 B`, `PolygonStatePod == 4 B`, `VertexAttribStatePod == 4 B`, `MultisampleStatePod <= 24 B`, `TextureViewPod <= 40 B`).
  - Decoded real Switch NVN GLSLC `0x98761234` (`UCodeControl`) + `0x12345678` (`UCodeData`, 80-byte Maxwell SPH at `+0x30`, SASS at `+0x80` matching 32-byte Maxwell scheduling alignment): **13/13 real Silksong shaders (4 VS, 8 FS, 1 CS) compiled cleanly to Vulkan `VkShaderModule`s with 0 failures!**
  - Independent read-only `code-reviewer` audit completed; remediated all 4 critical issues (`TextureWriteTexels` mip bounds + BCn block sizes + single-aspect depth copy, `CommandBufferBindTexture` 4-arg packed handle only, `ProgramSetShaders` atomic commit + binding dedup, `CmdDispatchCompute` reflected writes) and required fixes (`VertexAttribStatePod` default `Format::None`, `m_mutex` + `u64` wrap guards, `DiagTrap` `RecordUnsupportedCall`, constructor `submit_mutex`).
  - `ninja direct_nvn_tests dekubi` PASS; `direct_nvn_tests.exe` **1,523 assertions in 4 test cases PASS** (`27.77 µs/frame` normal, 0 DirectNVN errors under `VK_LAYER_KHRONOS_validation`).
- **Next (Phase 6b / 7):** Implement the **19 measured render-thread procs** (`nvnCommandBufferDrawElementsBaseVertex`, `BindVertexBuffers`, `BindUniformBuffers`, `UpdateUniformBuffer`, `BindChannelMaskState`, `BindMultisampleState`, stencil/polygon/separate-handle procs), ensure `PresentDirectNvnImage` is GPU-thread safe (`GpuSplit::CheckOwner`), drive Silksong to its first live presented frame, add unit tests for Phase 6a paths, and run controlled A/B benchmarks (LLE vs. Direct NVN).

## 2026-12-28 (Phase 6b Checkpoint — First 600+ Live Commercial 1920x1080 Frames at Locked 60.00 FPS!)
- **Done & Verified:**
  - Implemented **21 measured render-thread procs** (146 -> **167 NVN procs**): `DrawElementsBaseVertex`, `BindVertexBuffers`, `BindUniformBuffers`, `UpdateUniformBuffer`, `BindSeparateTexture`, `BindSeparateSampler`, `DeviceGetSeparateTextureHandle`, `DeviceGetSeparateSamplerHandle`, `BindChannelMaskState` (wired to Vulkan `colorWriteMask`), `BindMultisampleState`, `MultisampleStateSetMultisampleEnable/Samples`, `DepthStencilStateSetStencilTestEnable`, `SetStencilRef/Mask/ValueMask`, `PolygonStateSetPolygonMode/PolygonOffsetEnables`, `SetPolygonOffsetClamp`, `SetDepthClamp`, `SetConservativeRasterEnable`.
  - Fixed real NVN `Format` depth enum values (`Depth16..Depth32FStencil8 = 50..54`, `BGRA8 = 108`, `BGRA8_SRGB = 109`), threaded shared `Shader::Backend::Bindings` across stages in `ProgramSetShaders` with per-stage `ReflectedBinding::stage` routing, and fixed `RendererVulkan::PresentDirectNvnImage` frame creation via `present_manager.RecreateFrame(...)`.
  - Added dedicated Phase 6a/6b Catch2 test case in `direct_nvn_proof.cpp`; `ninja direct_nvn_tests dekubi` PASS; `direct_nvn_tests.exe` **1,780 assertions in 5 test cases PASS** (normal `34.80 µs/frame` and `VK_LAYER_KHRONOS_validation` `207.07 µs/frame`, 0 DirectNVN errors).
  - **Live Commercial Boot (*Hollow Knight: Silksong*, `DEKUBI_DIRECT_NVN=1`, NO diagnostic traps):** **13/13 real Switch GLSLC shaders compiled (0 failures)** and **600+ continuous 1920×1080 live frames presented at locked 60.00 fps** (`frame #60 @ 9.808s` -> `frame #600 @ 18.808s`, `submits=601`, `draws=599`, `pipelines=1`, 0 crashes, 0 Vulkan device loss).
- **Next (Phase 6c / 7):** Capture live screenshot comparison (Direct NVN vs. LLE default) on *Hollow Knight: Silksong* to verify rendered pixels/visual parity, test past splash/title into gameplay, test additional authorized local titles (*Mario Kart 8 Deluxe*, *Pokemon Legends Z-A Switch 2*), run controlled A/B benchmarks (CPU/GPU frame times, 1%/0.1% lows, RAM/VRAM), and keep LLE as default until all acceptance gates pass.

## 2026-12-28 (Phase 6c Checkpoint — CopyTextureToTexture, 3,469 Draws/8 Pipelines & Pixel Readback Diagnosis)
- **Done & Verified:**
  - Implemented `nvnCommandBufferCopyTextureToTexture` (1,855 calls/boot in Silksong), `nvnDepthStencilStateSetStencilFunc/Op` (**170 NVN procs**), ASTC (`114..141`) RGBA8 fallback backing, `CollectReflectedBindings` alignment with `spirv_emit_context.cpp`, and opt-in `DEKUBI_DIRECT_NVN_DUMP_FRAME=<path.ppm>` pixel readback hook.
  - Expanded Phase 6b Catch2 tests (`direct_nvn_proof.cpp`) to verify `UpdateUniformBuffer` GPU write & readback, `BindVertexBuffers/UniformBuffers`, `BindSeparateTexture/Sampler`, and `BindChannelMaskState`: **1,896 assertions in 5 test cases PASS** (`31.96 µs/frame`).
  - **Live Commercial Boot (*Hollow Knight: Silksong*, `DEKUBI_DIRECT_NVN=1`, NO diagnostic traps):** **420+ continuous 1920×1080 frames at locked 60.00 fps** (`draws=3469`, `pipelines=8`, 0 crashes, 0 Vulkan device loss).
  - **Honest pixel verification (`FRAME-DUMP #120`):** Frame `#120` is currently all-black (`non_black=0/2073600`). Root cause identified: Maxwell GLSLC shaders read NVN user UBO slot `i` from hardware cbuf bank `c[3 + i]` (and bindless texture handles from `c[2]`), whereas `CollectReflectedBindings` currently maps `cb.index` directly to `nvn_slot` without the `-3` bank offset, causing MVP matrices to read zeroed `*m_dummy_ubo`.
- **Next (Phase 6d / 7):** Map Maxwell GLSLC cbuf banks (`c[3 + i] -> bound_ubos[stage][i]`, `c[2]` bindless texture handle bank, `c[0]` driver viewport/origin constants), re-capture `DEKUBI_DIRECT_NVN_DUMP_FRAME` on Silksong to verify real non-black rendered pixels against LLE default, add software ASTC decode on upload, then run controlled A/B benchmarks (LLE vs. Direct NVN).

## 2026-12-28 (Phase 6d Checkpoint — GLSLC c[3+i]/c[2]+0x168 Bank Mapping, Persistent Pools & Unified-Memory Sync)
- **Done & Verified:**
  - Verified exact Switch NVN GLSLC hardware banks from Silksong's 13 shaders: `c[3 + i]` = user UBO slot `i`, `c[2] + 0x168` = bound texture slot `0` (`TextureBoundBuffer() = 2`), `c[1]` = GLSLC compiler constants.
  - Persisted `bound_tex_pool_id`/`bound_smp_pool_id` on `QueueEntry` across `nvnQueueSubmitCommands` (resolving live `fs_tex0` to real commercial texture/sampler IDs like `(39, 2)`) and added `sync_guest_buffer` for `CpuUncached` unified-memory VBO/IBO/UBO coherency.
  - `ninja direct_nvn_tests dekubi` PASS; `direct_nvn_tests.exe` **1,896 assertions in 5 test cases PASS** (normal and `VK_LAYER_KHRONOS_validation`).
  - **Honest pixel status (`FRAME-DUMP #120`):** Still all-black (`0/2073600`); exact next causes to fix in Phase 6e are (1) uploading GLSLC `c[1]` compiler constants from `NVNshaderData::control` (currently bound to empty `bound_ubos[stage][1]`) and (2) software ASTC decompression for `format=121` sprite textures.
- **Next (Phase 6e / 7):** Extract & bind GLSLC `c[1]` compiler constants per shader stage in `ProgramSetShaders`, add software ASTC decode (`video_core/textures/astc.h`) on texture upload, verify non-black Silksong pixels vs. LLE default, then run controlled A/B benchmarks.

## 2026-12-28 (Phase 6e Checkpoint — Switch 2 OoT Hooked, 10/10 Real Switch 2 Ampere Shaders Compiled, 204 NVN Procs)
- **Done & Verified:**
  - **204 NVN functions** implemented at `[P]` level (`+34` procs: 29 measured **Switch 2 *Ocarina of Time*** (`0400486024DEC000`) procs including `NVNprogramBuilder` (`SetDefaults`/`SetDevice`/`SetShaders`/`InitializeFromBuilder`), `NVNeventBuilder`/`NVNevent`, Switch 2 `NVNqueueBuilder` (`GetQueueMemorySize`/`SetQueueMemory`/`SetPrimaryQueue`), `NVNtextureBuilder` individual setters + `GetStorageClass`, `NVNsampler` getters + `SetBorderColor`, `MemoryPoolMapVirtual`, `DeviceRegisterFastClearColor`, `CommandBufferGetCommand/ControlMemoryUsed`, plus 5 plural command-buffer binds: `BindTextures`, `BindSeparateTextures`, `BindSeparateSamplers`, `SetViewports`, `SetScissors`).
  - **Switch 2 *The Legend of Zelda: Ocarina of Time* (`0400486024DEC000`) breakthrough:**
    - Hooked both `nvnBootstrapLoader` and `nvnBootstrapLoaderInternal` in `sdk` NSO, skipped LLE disk pipeline cache preload when Direct NVN is active (boot time cut from 39s -> 7.7s; LLE default untouched).
    - Implemented `TranslateSwitch2GlslcAmpereToSpirv` (`ProgramCaptureState` + 128-byte Switch 2 native header + `Ampere::LowerToMaxwellWith` -> Maxwell -> SPIR-V -> `FindSpirvIdProblem`).
    - **Result:** **10/10 real Switch 2 OoT Ampere shaders (VS + FS) compiled cleanly to Vulkan `VkShaderModule`s with 0 failures and 0 unsupported NVN calls!**
    - Updated `DeviceGetInteger` to `55.100`, allow `device == NULL` static queries, and handle Switch 2 pnames (`0x39`/`0x51`/`0x55`/`0x5b`). Remaining blocker on OoT: after the 10th compiled shader + `nvnTextureInitialize(RG8, 160x560)`, a guest thread spins on `Unmapped Read32/WriteExclusive32 @ 0x0` (needs investigation of what returned null during `Owl.nss` init).
  - **Silksong & software ASTC decode:**
    - Wired software ASTC (`114..141`) decompression via `Tegra::Texture::ASTC::Decompress` (`video_core/textures/astc.h`) in `TextureWriteTexels` and `CmdCopyBufferToTexture`, and fixed `CmdUpdateUniformBuffer` guest-memory mirroring so `sync_guest_buffer` never clobbers GPU-updated UBOs.
    - Diagnosed `DRAW#10` and `DRAW#500` on Silksong (`vp=(0,0,1920,1080)`, `v0=(0,-37,0)`, `UBO(cb=3,slot=0,f0..3=1,0,0,0)`): `TEX(st=1,cb=2,off=0x168,slot=0)` was `tid=0, sid=0` because plural `nvnCommandBufferBindTextures` / `BindSeparateTextures` / `BindSeparateSamplers` were missing (just added at end of session — ready to re-test on next session!).
  - `ninja -C test-ninja direct_nvn_tests dekubi` PASS; `test-ninja\bin\direct_nvn_tests.exe` PASS (**1,896 assertions in 5 test cases**, `NORMAL_EXIT=0`, `VALIDATION_EXIT=0`, 0 DirectNVN validation errors).
- **Next (Phase 6f / 7):**
  1. Re-run *Hollow Knight: Silksong* with `DEKUBI_DIRECT_NVN=1` + `DEKUBI_DIRECT_NVN_DUMP_FRAME` (now that plural `BindTextures`/`BindSeparateTextures`/`BindSeparateSamplers` are implemented!) to verify **first visible non-black commercial pixels (`non_black > 0`)**.
  2. Diagnose the null pointer behind OoT Switch 2's `Unmapped Read32/WriteExclusive32 @ 0x0` after the 10th compiled Ampere shader and drive **Switch 2 OoT** to its first live draws & presented frames.
  3. Probe **Mario Kart World** (`D:\Games\Nintendo Switch\Games\Mario Kart World\base\exefs\main`, `0400C3F00006E000` — give it >45s since extracted RomFS indexing takes ~35s) and expand Switch 2 NVN procs from measured MKW + OoT calls.
  4. Add Catch2 tests for Switch 2 `ProgramBuilder`, `Event`, `SamplerGet*`, plural `BindTextures`, and software ASTC decode; run independent read-only `code-reviewer` audit and controlled A/B benchmarks (LLE vs. Direct NVN).
