# Direct NVN HLE Research — Dekubi Ally

## 1. Repository & Verified Checkpoint
- **Repository:** `C:\Users\User\projects\Fritchii` (Dekubi Ally on Fritchii v6.5 core)
- **Branch:** `compute-stalls`
- **HEAD:** `bc9f525d04dff05d09045dc6489bf663f90dfce9` (*Version 3.0.6: Auto window filter runs FSR 1 again, faster SSA rewrite on by default, log spam fixes*)
- **Pre-existing working tree changes (preserved untouched):**
  - `M AGENTS.md`, `M CLAUDE.md`, `M src/shader_recompiler/ir_opt/global_memory_to_storage_buffer_pass.cpp`, `M user/config/custom/0400486024DEC000.ini`
- **Build system:** CMake + Ninja + **Clang 22.1.8 (`clang-cl.exe`)** in `test-ninja/` (`YUZU_TESTS=ON`, Catch2 v3.13.0, `sirit` v1.0.7, `SPIRV-Headers`, `VulkanMemoryAllocator`, `dynarmic`). MSVC `cl.exe` is forbidden.
- **Local Vulkan SDK tools:** `C:\VulkanSDK\1.4.363.0\Bin\spirv-val.exe`, `glslangValidator.exe`, `glslc.exe`.
- **Golden backup:** `dekubi.exe.v115` (untouched).
- **Usage monitoring note:** Five-hour and weekly plan usage counters are not exposed by the tool runtime in this environment; per `stop-at-usage-limit`, we checkpoint and update handoff documents after each finished piece.

---

## 2. Existing Graphics Stack Audit (Offline Codebase Findings)

### 2.1 Guest Execution, Loader & HLE Interception Hooks
- **NSO Loading & Dynamic Symbols:**
  - `src/core/loader/nso.cpp` decompresses and maps `rtld`, `main`, `subsdk*`, and `sdk` NSOs into guest virtual address space.
  - `src/core/arm/symbols.cpp` (`Core::Symbols::GetSymbols`) already parses `MOD0` headers and ELF `.dynsym`/`.dynstr` tables from guest memory to resolve exported symbol offsets (including `nvnBootstrapLoader` in the `sdk` NSO).
- **Existing Dynarmic Native Interception Patterns:**
  - `src/core/arm/dynarmic/host_routines.h/.cpp` + `arm_dynarmic_64.cpp:145-190, 250-260`: injects `BRK #imm` in `MemoryReadCode` (guest RAM untouched), catches `Exception::Breakpoint` inside `ExceptionRaised`, accesses `Dynarmic::A64::Jit` registers (`x0..x30`, `SP`, `PSTATE`), runs native C++ host code, sets `x0` and `PC`, and resumes without exiting the JIT run loop.
  - `src/core/arm/dynarmic/window_trace.h` + `src/tests/core/window_trace.cpp`: already demonstrates standalone `Dynarmic::A64::Jit` unit tests executing synthetic ARM64 code with `BRK`-based interception and register preservation checks.
  - `src/core/hle/kernel/svc.cpp:2545-2578`: supports custom SVCs (`0x80` Switch 2 `svcSetGpuMemoryAttribute`, `0xF3` OoT poll backoff).
- **Key Insight for Direct NVN:**
  - Instead of patching hundreds of individual NVN functions inside the guest `sdk` NSO, intercepting `nvnBootstrapLoader` (and returning synthetic guest-executable trampoline addresses from `nvnDeviceGetProcAddress`) cleanly intercepts the entire NVN API surface with a single compact stub table (`BRK #imm; RET` per function ID).

### 2.2 Guest Memory, GPU Memory & Resource Ownership
- **Three Distinct Address Spaces (NEVER interchangeable):**
  1. **Guest CPU `VAddr`** (`Core::Memory::Memory`, 4 KiB pages, `src/core/memory.h:47-48`, `memory.cpp:254-374`): A contiguous guest `VAddr` range can be backed by **discontiguous** physical/host pages in `DeviceMemory::buffer`. Any CPU <-> GPU transfer MUST use `ReadBlockUnsafe` / `WriteBlockUnsafe` (or page-walked `GetSpan`), never a single `GetPointer(vaddr)` + `memcpy(size)`.
  2. **Host `void*` pointer**: Host process VA inside `DeviceMemory::buffer` or VMA allocations. Never exposed to guest memory as raw pointers.
  3. **GPU `NVNbufferAddress` (`GPUVAddr`)**: Separate 64-bit GPU virtual address space allocated per `NVNmemoryPool` and resolved via an ordered interval table `[gpu_base, gpu_base + size) -> (pool_id, offset)`.
- **Vulkan Memory & Staging Infrastructure (`Vulkan::MemoryAllocator`, `Vulkan::StagingBufferPool`):**
  - `src/video_core/vulkan_common/vulkan_memory_allocator.h/.cpp`: VMA wrapper with `MemoryUsage::{DeviceLocal, Upload, Download, Stream}`, `SmallCard` budget awareness (`< 9 GiB` discrete GPUs), UMA 4 GiB/6 GiB caps (`deck`/`ally`/`low` handheld tiers), and dedicated depth/RT pools.
  - `src/video_core/renderer_vulkan/maxwell_to_vk.h/.cpp` & `src/video_core/textures/decoders.h/.cpp`: Reusable format tables (`PixelFormat` -> `VkFormat`) and Tegra block-linear / Switch 2 XOR GOB swizzle/unswizzle helpers.

### 2.3 Vulkan Renderer, Scheduler & Device Capabilities
- **Ownership (`src/video_core/video_core.cpp:49-68`, `renderer_vulkan.h:83-112`):**
  - `VideoCore::CreateGPU` constructs `Tegra::GPU` and `Vulkan::RendererVulkan`, which owns `vk::Instance`, `Vulkan::Device`, `Vulkan::MemoryAllocator`, `Vulkan::StateTracker`, `Vulkan::Scheduler`, `Vulkan::Swapchain`, `Vulkan::PresentManager`, `Vulkan::BlitScreen`, `Vulkan::RasterizerVulkan`, and `FrameGen`.
- **Headless `Vulkan::Device` Support (Verified in Code):**
  - `Vulkan::OpenLibrary(nullptr)` + `Vulkan::CreateInstance(..., WindowSystemType::Headless, enable_validation)` + `Vulkan::Device(instance, physical_device, VK_NULL_HANDLE, dld)` explicitly skips `VK_KHR_swapchain`, disk pipeline cache I/O, and present-queue requirements (`vulkan_device.cpp:695-700, 1335, 2077-2079`).
- **Critical Vulkan Feature Constraints on `Vulkan::Device`:**
  - `VK_KHR_dynamic_rendering` / Vulkan 1.3 `dynamicRendering` is **NOT** enabled -> Direct NVN **must** use cached `VkRenderPass` + `VkFramebuffer` (compatible with 100% of supported GPUs).
  - `VK_EXT_shader_object` is **NOT** enabled -> Direct NVN uses standard `VkPipeline` caching.
  - `runtimeDescriptorArray` / `UpdateAfterBind` are explicitly disabled (`vulkan_device.cpp:976-993`) -> Direct NVN uses standard descriptor sets / per-frame descriptor pools (or `VK_KHR_push_descriptor` when available).
  - `VK_EXT_extended_dynamic_state3` is disabled by default (`EDS2`) -> bake blend/color-mask state into pipeline keys rather than relying on EDS3.

### 2.4 Shader Recompiler & SPIR-V Validation
- `Shader::Environment` (`src/shader_recompiler/environment.h:76-188`) has **zero dependency** on `Tegra::Engines::Maxwell3D` or `Tegra::MemoryManager`.
- `src/shader_recompiler/` already models:
  - 0x50-byte `ProgramHeader` (SPH) (`program_header.h:29-220`)
  - NVN `c0` storage buffer descriptors (`0x110` VS/Task, `0x210` TCS, `0x310` TES/Mesh/CS, `0x410` GS, `0x510` FS; 16 slots × 16 bytes) (`nvn_storage_descriptor.h`)
  - Switch 2 Ampere -> Maxwell lowering (`frontend/ampere/lower_to_maxwell.h`)
- **Validation:**
  - In-process: `Vulkan::FindSpirvIdProblem(std::span<const u32>)` (`vk_shader_util.h:27`) + `vkCreateShaderModule` with validation layers.
  - Offline Khronos spec validation: `C:\VulkanSDK\1.4.363.0\Bin\spirv-val.exe`.

### 2.5 Queue Synchronization & Presentation
- `Vulkan::MasterSemaphore` provides monotonic submission ticks (`NextTick`, `IsFree`, `Wait`) backed by `VK_KHR_timeline_semaphore` with a `VkFence` fallback.
- `NVNsync` maps directly to `{ u64 tick; }` (with `nvnQueueFenceSync` flushing/stamping a tick and `nvnSyncWait` waiting on that tick).
- **Presentation:**
  - Isolated/headless proof: offscreen `vk::Image` + `MemoryUsage::Download` readback buffer (`DownloadColorImage` pattern).
  - Full emulator integration (Phase 5): hand presented `NVNtexture` `VkImage`/`VkImageView` to `BlitScreen` / `PresentManager` so Dekubi Ally's upscalers (DLSS/FSR/XeSS/PSSR), Frame Gen (`HAS_LSFG`), and overlays remain intact.

---

## 3. Open External Research Questions (For Owner Investigation with Gemini)
Because this workspace is strictly offline and clean-room (no proprietary/leaked SDKs or external web access), the following specific questions are recorded for the owner to verify externally when moving from synthetic workloads to commercial Switch 1 / Switch 2 titles:

1. **Switch 2 (`NX2`) NVN Bootstrap & ABI Differences:**
   - Does Switch 2 still bootstrap exclusively through `nvnBootstrapLoader("nvnDeviceGetProcAddress")` exported from the `sdk` NSO, or does NX2 introduce a new bootstrap symbol (e.g., `nvn2BootstrapLoader` or additional `nn::gfx` / NVN v2 entry points)?
2. **Exact Public Opaque Object Sizes & Alignments (Switch 1 vs. Switch 2):**
   - What are the exact byte sizes and alignments of `NVNdevice`, `NVNqueue`, `NVNmemoryPool`, `NVNbuffer`, `NVNtexture`, `NVNsampler`, `NVNprogram`, `NVNcommandBuffer`, `NVNsync`, `NVNwindow`, and all `*Builder` / `*State` structs across NVN API versions (specifically NVN 53.x–55.x on Switch 1 and NX2)?
   - *Our design mitigation:* Our Direct NVN layer stores only a 16-byte tagged handle header `{magic, generation, id, flags}` inside guest-allocated opaque structs, which safely fits inside any struct >= 16 bytes without overwriting adjacent guest memory, and validates builder sizes conservatively.
3. **NVN Shader Control / Binary Container Format (`NVNshaderData`):**
   - What is the exact public layout of the NVN shader control section (`control` pointer in `NVNshaderData`) across NVN versions (specifically the offsets to the `0x50`-byte SPH, bytecode offset/size, local/shared memory sizes, and Switch 2 Ampere shader metadata)?
4. **NVN Bindless Texture/Sampler Pool Layout (`NVNtexturePool`, `NVNsamplerPool`):**
   - When commercial games register TIC/TSC entries via `nvnTexturePoolRegisterTexture` / `nvnSamplerPoolRegisterSampler` and pass 32-bit/64-bit `NVNtextureHandle` values inside uniform buffers, do Switch 2 titles still pack `(texture_id | (sampler_id << 20))` or a modified handle bit layout?
5. **Custom Microcode / Undocumented NVN Extensions:**
   - Which Switch 2 titles (such as *The Legend of Zelda: Ocarina of Time* `0400486024DEC000`) use `nvnCommandBufferCallCommands`, `nvnCommandBufferCopyCommands`, `nvnDeviceGetInteger` quirks, or NVN debug/DLSS extensions that need explicit handling before Direct NVN can replace LLE?
