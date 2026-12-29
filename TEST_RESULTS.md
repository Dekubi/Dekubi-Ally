# Direct NVN Test Results — Dekubi Ally

## Environment
- **Date:** 2026-12-28
- **Repository:** `C:\Users\User\projects\Fritchii` (branch `compute-stalls`, base `bc9f525d0`)
- **Compiler & Build System:** Clang 22.1.8 (`clang-cl.exe`) + Ninja in `test-ninja/` (MSVC not used)
- **SPIR-V Toolchain:** Vulkan SDK 1.4.363.0 (`glslangValidator.exe`, `spirv-val.exe`)

---

## 1. Offline SPIR-V Validation (`spirv-val.exe --target-env vulkan1.1`)
| Shader | Command | Result |
|---|---|---|
| `proof.vert.spv` | `spirv-val.exe --target-env vulkan1.1 proof.vert.spv` | **PASS** (exit 0) |
| `proof.frag.spv` | `spirv-val.exe --target-env vulkan1.1 proof.frag.spv` | **PASS** (exit 0) |
| `proof.comp.spv` | `spirv-val.exe --target-env vulkan1.1 proof.comp.spv` | **PASS** (exit 0) |

Additionally, every shader passed into `DirectNvnRuntime::ProgramSetShaders` is checked in-process with `Vulkan::FindSpirvIdProblem(words)` before `Vulkan::BuildShader`.

---

## 2. Isolated ARM64-to-Vulkan Proof & Phase 4 Verification (`direct_nvn_tests.exe`)
Command:
```cmd
cmd /c 'call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >NUL && cd /d C:\Users\User\projects\Fritchii\test-ninja && ninja direct_nvn_tests dekubi && bin\direct_nvn_tests.exe && set VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation && bin\direct_nvn_tests.exe'
```

### Results (Phase 6c Checkpoint — 3,469 Live Commercial Draws & Honest Pixel Diagnosis)
- **Build (`ninja direct_nvn_tests dekubi`):** **PASS** (exit 0; Clang 22.1.8 + Ninja).
- **Normal execution (`bin\direct_nvn_tests.exe`):**
  - `All tests passed (1896 assertions in 5 test cases)` (`31.96 µs/frame` / `7.99 µs/draw`; includes GPU write-and-readback verification of `nvnCommandBufferUpdateUniformBuffer`, `BindVertexBuffers`, `BindUniformBuffers`, `BindSeparateTexture/Sampler`, `BindChannelMaskState`, `BindMultisampleState`).
- **Live Commercial Boot (*Hollow Knight: Silksong*, `DEKUBI_DIRECT_NVN=1`, NO diagnostic traps):**
  - **13/13 real Switch GLSLC shaders compiled (0 failures)**; **420+ continuous 1920×1080 frames at locked 60.00 fps** (`submits=421`, `draws=3469`, `pipelines=8`, 0 crashes, 0 Vulkan device loss, 0 missing texture formats).
  - **Honest pixel verification (`DEKUBI_DIRECT_NVN_DUMP_FRAME` on frame `#120`):** `1920x1080 fmt=37 non_black=0/2073600 avg_rgb=(0,0,0)` — output is currently all-black because Maxwell GLSLC shaders read user UBO slot `i` from hardware cbuf bank `c[3 + i]` (and bindless texture handles from `c[2]`), whereas `CollectReflectedBindings` currently maps `cb.index` directly to `nvn_slot` without the `-3` GLSLC bank offset (causing MVP matrices to read zeroed `*m_dummy_ubo`). Fixing cbuf bank mapping is the immediate next step (Phase 6d).
- **Independent Read-Only Code Review (Phase 6a):**
  - Audited by `code-reviewer` subagent; all 4 critical findings (`TextureWriteTexels` mip bounds + BCn block sizes + single-aspect depth copy, `CommandBufferBindTexture` removing scratch `x4` heuristic, `ProgramSetShaders` atomic commit + `VUID-00279` binding dedup, `CmdDispatchCompute` reflected descriptor writes) and required fixes (`VertexAttribStatePod` `Format::None` default, `m_mutex` + `u64` wrap guards, `DiagTrap` `RecordUnsupportedCall`, constructor `submit_mutex`) were remediated and re-verified.

### Verified Capabilities in `direct_nvn_proof.cpp`
1. **Guest ABI & Isolation (`[direct_nvn][abi]`):**
   - Real ARM64 `BLR` execution inside `Dynarmic::A64::Jit` trapping via `TrampolineTable` (`BRK #0; RET`).
   - `nvnBootstrapLoader("nvnDeviceGetProcAddress")` and `nvnDeviceGetProcAddress` resolution.
   - Unsupported proc lookup (`"nvnDefinitelyUnsupportedProc"`) returns `0` and increments `unsupported_proc_lookups` (no silent stub).
   - AAPCS64 narrow `NVNboolean` upper-bit masking (`0xDEADBEEF12345600` -> `false`, `0xDEADBEEF12345601` -> `true`).
   - Strict address-space separation (`guest_vaddr != host_ptr != gpu_addr`), interval-table lookup, out-of-bounds rejection, `u64` wrap-around overflow rejection (`FlushMappedRange` and `ResolveGpuAddress`), and use-after-finalize rejection.
2. **End-to-End Graphics Proof (`[direct_nvn][vulkan]`):**
   - Zero `Tegra::GPU`, zero `DmaPusher`, zero `Maxwell3D` (`stats.bypassed_gpu_emulation == true`).
   - Real headless `Vulkan::Device` + `Vulkan::MemoryAllocator` rendering 64×64 RGBA8 + D32F targets with pixel-exact readback assertions:
     - Clear color + clear depth (`1.0f` passed via ARM64 `s0`).
     - Direct triangle (`DrawArrays`, `z=0.8`, red `(255,0,0)`).
     - Indexed textured quad (`DrawElements` U16, `z=0.5`, 2×2 RGBA8 checkerboard uploaded via `CopyBufferToTexture`, proving both white `(255,255,255)` and green `(0,255,0)` texels and depth occlusion over `z=0.8`).
     - Far yellow triangle (`z=0.9`) proving depth test rejection everywhere closer geometry wrote depth.
     - Alpha-blended blue quad (`SrcAlpha` / `OneMinusSrcAlpha`, `alpha=0.5`) over red proving purple `(120..136, 0, 120..136)`.
     - `nvnQueueFenceSync` + `nvnSyncWait` + `nvnQueuePresentTexture` + `nvnQueueFinish`.
     - 50-frame multi-frame replay proving 100% pipeline cache hit rate after frame 1 (`pipelines=2`, `cache_hits=202`).
3. **Compute, Buffer Copies, Barriers, Coherency & Deferred Destruction (`[direct_nvn][compute][coherency]`):**
   - `FlushMappedRange` -> `CopyBufferToBuffer` -> `Barrier` -> `DispatchCompute(4, 1, 1)` (64 invocations: `values[i] = values[i] * 3 + 7`) -> `Barrier` -> `FenceSync` + `SyncWait` -> `InvalidateMappedRange` -> verified all 64 `u32` results exact.
   - Finalized `NVNprogram` and `NVNmemoryPool` while a submission was in-flight, followed by `nvnQueueFinish`, verifying deferred Vulkan resource reclamation without crashes or validation errors.
4. **Packed `NVNtextureHandle` Pools, Maxwell & Switch 2 Ampere Binary Shader Bridge (`[direct_nvn][pool][shader_recompiler]`):**
   - Verified `NVNtexturePool` / `NVNsamplerPool` / `nvnDeviceGetTextureHandle` bit packing (`(tex_slot | (smp_slot << 20))`).
   - Verified real Maxwell compute binary (`0xE30000000007000F` `EXIT`) translated through `DirectNvnShaderEnvironment` -> `Shader::Maxwell::Flow::CFG` -> `TranslateProgram` -> `SPIRV::EmitSPIRV` -> `Vulkan::FindSpirvIdProblem` -> `Vulkan::BuildShader` (`vkCreateShaderModule`) on real headless Vulkan with zero `Maxwell3D` dependency.
   - Verified real Switch 2 Ampere compute binary (`0x94d` `EXIT`) lowered via `Shader::Ampere::LowerToMaxwellWith` -> Maxwell -> SPIR-V -> `VkShaderModule` on real Vulkan with 0 validation errors.
   - Verified truncated/OOB Maxwell binary fails cleanly via `Shader::RuntimeError` (no hang, no crash).
   - Verified live `PresentCallback` + external `VkQueue` submit mutex (`SetQueueSubmitMutex`) on `nvnQueuePresentTexture` (non-null `VkImage`/`VkImageView`, exact 32×16 dimensions, 0 CPU readback stall).
   - Verified `ParseNvnShaderControl` recognizes raw 0x50-byte Maxwell SPH (`sph_type == 1|2`) + synthetic `"DSPV"`/`"MXWL"`/`"AMPR"` headers cleanly.

---

## 3. Independent Offline Code Review Findings & Remediation
An independent read-only `code-reviewer` subagent audited all new Direct NVN files and flagged 5 critical issues + 5 required changes.

### Remediated & Re-Verified (1,288 assertions + Vulkan validation PASS)
- Fixed `u64` addition overflow in `MemoryPoolFlushMappedRange`, `MemoryPoolInvalidateMappedRange`, `BufferInitialize`, and `MemoryPoolInitialize` (`AlignUp` 64 GiB cap).
- Added 16 MiB SPIR-V size cap, `sd.data` fallback when `spirv_vaddr == 0`, and tick-deferred retirement when replacing shaders in `ProgramSetShaders`.
- Unified per-queue ticks onto a single global monotonic `m_global_submitted_tick` timeline with `SafeCompletedTick()` across all alive queues and fixed `QueuePresentTexture` completion tracking.
- Added complete `alive && generation == hdr->generation` checks across all handle lookups (`DeviceGetInteger`, `QueueFlush`, `QueueFenceSync`, `QueueWaitSync`, `SyncWait`, `QueuePresentTexture`, `ReadLastPresentedPixels`, `CommandBufferAdd*Memory`) plus `queue_generation` in `SyncEntry` and `pool_generation` in `BufferEntry`.
- Fixed signed-to-unsigned count handling in `guest_abi.cpp` (`NarrowS32`), negative draw/copy offset/bounds rejection, single-aspect `VkBufferImageCopy`, `depth_mask`/`stencil_mask` clear handling, and vertex attribute enable/stream/format validation.

### Open Review Items Deferred to Phase 5b (Tracked Explicitly)
1. **Multi-slot/per-stage descriptor set layouts** (currently 1 UBO, 1 sampler, 1 SSBO across stages; commercial titles need per-stage multi-slot bindings).
2. **Switch 2 Ampere shader lowering** (`Ampere::LowerToMaxwellWith`) & full NVN shader control container parsing (awaits owner external research Q3).
3. **Live `DynarmicCallbacks64` trap wiring & `PresentManager` bridge** (opt-in `Settings::values.direct_nvn`, `CoreMemoryGuestView`, `DirectNvnSession::FindBootstrapLoaderInProcess`, and `RendererVulkan::GetDevice()`/`GetMemoryAllocator()` are in place; live game hook + `PresentManager` handoff is next).

---

## 3b. Ocarina of Time (Switch 2) on Direct NVN, 2026-12-29, commit `0c7c320fb`
- `17c5ccc1e`: 26 cases, 59959 assertions pass, normally and under the validation layer (same two messages); the thread tests passed 60 times in a
  row. Kakariko walk: 4,980 frames, no crash, same three known log errors. An earlier walk on `0d9b9b440` (4,920 frames, no crash) was in
  another save slot. In the Kakariko doorway the picture was compared by eye with the default renderer: same scene, lighting and HUD. Four rounds of independent read-only review; the last one
  found nothing that blocks this branch, and its two confirmed faults are fixed in `17c5ccc1e` (not reviewed again).
- Link turning solid red is the game's low-health effect, not a fault.
- `749e7f90d`: 24 cases, 56563 assertions pass, normally and once under the validation layer (same two messages). Kakariko walk: 5,940 frames, no crash,
  same three known log errors. Independent read-only review: the same bytes are sent in the same order. Link still turns solid red at times.
- `101b58d44`: 24 cases, 56563 assertions pass, normally and once under the validation layer (same two messages). The ASTC test now runs with RGBA8
  and BC3 storage, a size that is no multiple of 4, and a write that would split a BC3 block. New since `d31ec4f21`: buffer getters, and a copy
  between two buffers. Not tested: small mip levels, copies between ASTC textures.
  Walks with camera and pause menu: Kakariko 5,640 frames, a Castle Town shop 7,380, no crash, same three known log errors, no refused texture write.
  Independent read-only review: its one serious finding (a BC3 image as the source of a blit) does not apply, Vulkan requires that support.
  Picture quality against the default renderer was looked at, not measured. Link still turns red at times in Kakariko.
- `d31ec4f21`: 22 cases, 55814 assertions pass, normally and once under the validation layer (same two messages). New tests: the order of
  submissions, fences and presents with the replay thread; a long submission in parts. Without the fix that copies each byte once, the
  second one reads 0 instead of 7 in 3 of 3 runs. Not covered: a race in `SyncWait` found by review. Taking its fix out does not fail the test.
  Walks with camera and pause menu: Kakariko 4,140 frames, a Castle Town shop 6,660, no crash, same three known log errors, no
  submission ran before its CPU signal. Link still turns solid red at times in Kakariko, as in older builds.
- `68bf77a60`: 21 cases, 6724 assertions pass, normally and once under the validation layer (same two messages). New test: four threads
  record while a fifth submits. With one of the new locks taken out it crashed in 3 of 3 runs. It runs without a race detector.
  Walks: Kakariko 6,300 frames, a Castle Town shop 5,280 twice, no crash, same three known log errors.
- `faab0e954`: 21 cases, 6724 assertions pass, normally and once under the validation layer. One Kakariko walk, over 4,600 frames, no crash,
  same three known log errors, no submit of an unknown command list.
- `568caa2e1`: 20 cases, 5403 assertions pass, normally and once under the validation layer (same two messages). Walks: Kakariko
  6,800 frames, a Castle Town shop 6,900, no crash, same three known log errors.
- `d708bf3fa`: 20 cases, 5403 assertions pass, normally and once under the validation layer (same two messages). Walks with camera and
  pause menu: Kakariko over 5,900 frames, a Castle Town shop over 5,700, no crash. One more Kakariko run went through a door and
  ended 24 s into the loading screen, so that change of area is not confirmed.
- `2444d49de`: 19 cases, 5000 assertions pass, normally and once under the validation layer (same two messages).
- `0c7c320fb`: 18 cases, 4659 assertions pass, also 7 times in a row under `VK_LAYER_KHRONOS_validation`. The layer
  reports only `VUID-vkCreateDevice-ppEnabledExtensionNames-01387` and `VUID-vkDestroyDevice-device-05137`, as before.
- Seen on screen with the owner's saves: Link's house, Hyrule Castle courtyard, Kakariko Village, a shop in Castle Town. Walking and camera work.
- No crash in any run (longest: over 5,300 frames). One compute shader is not translated (73 storage buffers, GitHub issue 5).
- Speed: see `BENCHMARKS.md`.

---

## 4. Untested / Not Yet Run
- Pre-existing `tests` target (`ninja tests`) has 3 unrelated pre-existing compile errors (`pipeline_cache_files.cpp`, `unbacked_fallback.cpp`, `texture_handles.cpp`); untouched by this work.
- Direct NVN: saving in the game, restart after a save, Castle Town outdoors, dungeons, and the validation layer inside the game.
- Existing LLE GPU renderer (`Tegra::GPU` + `Vulkan::RasterizerVulkan`) remains the default and fallback; no changes were made to it.
