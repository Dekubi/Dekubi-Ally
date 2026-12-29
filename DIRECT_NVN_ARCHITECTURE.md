# Direct NVN HLE Architecture — Dekubi Ally

## 1. Design Principles
1. **Strict Fallback Preservation:** The existing LLE GPU pipeline (`Tegra::GPU` + `Vulkan::RasterizerVulkan`) remains the default and session-level fallback until Direct NVN passes all compatibility, correctness, and A/B performance gates.
2. **Strict Address-Space Separation:** Guest CPU `VAddr`, Host `void*`, and GPU `NVNbufferAddress` are distinct typed domains. Guest memory never stores raw host pointers; opaque NVN structs hold only a 16-byte generation-checked handle header (`magic`, `generation`, `id`, `flags`).
3. **Zero Low-Level GPU Emulation in the Direct Path:** `nvnCommandBuffer*` calls record lightweight host command tokens directly. At `nvnQueueSubmitCommands`, the Vulkan backend translates tokens directly to `VkCommandBuffer` calls — completely bypassing `Tegra::DmaPusher`, `Tegra::Engines::Maxwell3D`, pushbuffers, and macro decoding.
4. **Explicit Unsupported Logging:** Every unimplemented or unknown NVN proc lookup, command, format, or state transition is explicitly logged and counted. No silent success stubs.
5. **Dual-Mode Hosting:** Core `src/video_core/direct_nvn/` depends only on `Vulkan::Device` + `Vulkan::MemoryAllocator` + `GuestMemoryView`, allowing both:
   - **Standalone headless execution** inside `tests.exe` with real `Dynarmic::A64::Jit` + real headless `Vulkan::Device`, and
   - **Opt-in co-hosting** inside `RendererVulkan` in `dekubi.exe`.

---

## 2. Module Ownership & File Layout (`src/video_core/direct_nvn/`)

| Module | Files | Domain Ownership |
|---|---|---|
| **NVN ABI & Types** | `nvn_types.h` | Clean-room NVN enums, structs, tagged handle header (`16 B`), compile-time size/alignment assertions. |
| **Guest ABI & Trampoline** | `guest_abi.h`, `guest_abi.cpp` | `GuestMemoryView`, `TrampolineTable` (`BRK #(0xD000+id); RET`), ARM64 AAPCS64 register/stack marshaling (`x0..x7`, `v0..v7`, narrow int/bool masking, `PC=LR`), `nvnBootstrapLoader` / `nvnDeviceGetProcAddress` dispatch. |
| **Memory & Resource Registry** | `resource_registry.h`, `resource_registry.cpp` | `NVNmemoryPool` interval table (`GPUAddr -> (pool, offset)`), `VkBuffer` pool backing, `NVNtexture` (`VkImage` + layout state) & `NVNsampler` (`VkSampler`), `NVNbuffer` views, CPU<->GPU flush/invalidate via `GuestMemoryView`, tick-deferred destruction queue. |
| **Command Recording** | `command_buffer.h`, `command_buffer.cpp` | Lightweight `CommandToken` stream (`NVNcommandBuffer`), `NVNcommandHandle` registry, guest command-memory accounting. |
| **Shader Translation & Validation** | `shader_translator.h`, `shader_translator.cpp` | `NVNprogram` stage storage, SPIR-V direct/translated payload handling, `Vulkan::FindSpirvIdProblem` pre-check, `VkShaderModule` cache, future `Shader::Environment` Maxwell/Ampere->SPIR-V bridge. |
| **Vulkan Replay, Sync & Present** | `vk_backend.h`, `vk_backend.cpp` | `DirectNvnBackend` owning `vk::CommandPool`, `vk::DescriptorPool`, `VkRenderPass`/`VkFramebuffer` cache, `VkPipeline` cache, `NVNqueue` submission & `NVNsync` tick/fence tracking, `NVNwindow` swapchain/offscreen readback presentation. |
| **Runtime Facade** | `direct_nvn_runtime.h`, `direct_nvn_runtime.cpp` | High-level `DirectNvnRuntime` tying registry, command recording, shader translator, and Vulkan backend together; metrics & bypass proof counters (`direct_draws`, `direct_submits`, `unsupported_calls`). |

---

## 3. Data Flow (Guest ARM64 -> Direct Vulkan)

```mermaid
flowchart LR
    Guest["Guest ARM64 Code (Dynarmic / NCE)"]
    Stub["Trampoline Stub (BRK #0xD000+id; RET)"]
    ABI["GuestAbiDispatcher (AAPCS64 Unpack)"]
    RT["DirectNvnRuntime"]
    Reg["ResourceRegistry (Interval Table + Tagged Handles)"]
    Cmd["CommandBuffer (CommandToken Stream)"]
    Shd["ShaderTranslator (SPIR-V + Validation)"]
    VK["DirectNvnVulkanBackend (VkRenderPass + VkPipeline + VkCommandBuffer)"]
    Pres["NVNwindow Present (Offscreen Readback or BlitScreen/PresentManager)"]

    Guest -->|"BL nvn..."| Stub
    Stub -->|"Exception::Breakpoint"| ABI
    ABI --> RT
    RT --> Reg
    RT --> Cmd
    RT --> Shd
    Cmd -->|"nvnQueueSubmitCommands"| VK
    Reg --> VK
    Shd --> VK
    VK -->|"nvnQueuePresentTexture"| Pres
```

---

## 4. ABI & Opaque Object Storage Contract

Every guest-allocated opaque NVN object (`NVNdevice`, `NVNqueue`, `NVNmemoryPool`, `NVNbuffer`, `NVNtexture`, `NVNsampler`, `NVNprogram`, `NVNcommandBuffer`, `NVNsync`, `NVNwindow`) begins with a 16-byte `OpaqueObjectHeader`:

```cpp
struct OpaqueObjectHeader {
    u32 magic;      // Unique per-object-type 4CC magic (e.g. 'NVND', 'NVNQ', 'NVNP', ...)
    u32 generation; // Monotonic allocation generation (detects use-after-finalize)
    u32 id;         // 1-based slot index in host ResourceRegistry
    u32 flags;      // State flags (initialized, finalized, etc.)
};
static_assert(sizeof(OpaqueObjectHeader) == 16);
static_assert(alignof(OpaqueObjectHeader) == 4);
```

- **State & Builder objects** (`NVNblendState`, `NVNdepthStencilState`, `NVNcolorState`, `NVNchannelMaskState`, `NVNpolygonState`, `NVNvertexAttribState`, `NVNvertexStreamState`, `*Builder`) are either stored as compact POD descriptors directly inside the guest struct (with `static_assert(sizeof(Pod) <= kMinGuestStructSize)`) or backed by `OpaqueObjectHeader` in the host registry.
- **ARM64 AAPCS64 Rules Enforced by `GuestAbiDispatcher`:**
  - Integer/pointer arguments 0..7 -> `x0..x7`; stack arguments -> `[sp + 0]`, `[sp + 8]`, ...
  - Floating-point arguments (`f32`/`f64`) -> `v0..v7` (low 32/64 bits of 128-bit SIMD registers).
  - Narrow types (`NVNboolean` = `u8` / `int`, `u8`, `u16`, `u32`, `s32`): explicitly masked on read (`static_cast<u32>(xN)`, `(xN & 0xFF) != 0`) because ARM64 callers are not required to zero upper bits of `xN` for narrow parameters.
  - Return value -> `x0` (zero-extended for `NVNboolean`/`u32`/`u64`), `PC` set to `x30` (`LR`).

---

## 5. Synchronization & Resource Lifetime
- Each `NVNqueue` maintains a monotonic `u64 next_tick` and `u64 completed_tick`, pairing each `vkQueueSubmit` with a recycled `vk::Fence` (or timeline semaphore value).
- `nvnQueueFenceSync(queue, sync, condition, flags)` flushes pending queue work if needed and stamps `sync->tick`.
- `nvnSyncWait(sync, timeout_ns)` polls/waits on the fence/timeline for `sync->tick`, returning `NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED`, `NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED`, or `NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED`.
- `nvnQueueFinish(queue)` waits for all submitted ticks on that queue and drains the `DeferredDestructionQueue`.
- Any `Finalize` call (`nvnBufferFinalize`, `nvnTextureFinalize`, `nvnMemoryPoolFinalize`, `nvnProgramFinalize`, `nvnSamplerFinalize`) clears the guest `OpaqueObjectHeader` magic (preventing use-after-free) and moves the underlying Vulkan handles to `DeferredDestructionQueue` tagged with `latest_submitted_tick`.
