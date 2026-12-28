# Direct NVN API Coverage Tracker

Legend:
- `[ ]` Not implemented (returns `0` from `nvnDeviceGetProcAddress` and logs explicitly)
- `[P]` Implemented & verified in Phase 3/4 isolated ARM64-to-Vulkan proof (`direct_nvn_tests.exe`)
- `[F]` Full production coverage verified on commercial Switch / Switch 2 workloads

**Summary:** 170 NVN functions implemented at `[P]` level (up from 167) and verified through `Dynarmic::A64::Jit` -> `GuestAbiDispatcher` -> `DirectNvnRuntime` -> `Vulkan::Device`, plus live commercial boot of *Hollow Knight: Silksong* (`DEKUBI_DIRECT_NVN=1`, no diagnostic traps) compiling **13/13 real Switch GLSLC shaders with 0 failures** and running **420+ continuous 1920×1080 frames at locked 60.00 fps (3,469 draws, 8 pipelines, 0 crashes, 0 Vulkan device loss)**. Honest frame pixel dump (`DEKUBI_DIRECT_NVN_DUMP_FRAME`) confirmed frame `#120` is currently all-black (`0/2073600` non-black pixels) due to Maxwell GLSLC constant-buffer bank mapping (`c[3 + i]` = NVN UBO slot `i`, `c[2]` = bindless texture handle bank) — next in Phase 6d. Existing LLE GPU renderer remains the untouched default and fallback (`[F]` = 0 until visual parity and A/B gates pass).

### Phase 6c Additions
- Implemented `nvnCommandBufferCopyTextureToTexture` (1,855 calls/boot in Silksong; bounds-checked `vkCmdCopyImage` / `vkCmdBlitImage`), `nvnDepthStencilStateSetStencilFunc`, `nvnDepthStencilStateSetStencilOp`, and ASTC (`114..141`) RGBA8 fallback backing.
- Aligned `CollectReflectedBindings` (`shader_translator.cpp`) with `spirv_emit_context.cpp` descriptor ordering (`texture_buffer_descriptors`, `image_buffer_descriptors`, `descriptorCount = td.count`).
- Added opt-in `DEKUBI_DIRECT_NVN_DUMP_FRAME=<path.ppm>` pixel-stats + PPM frame readback hook in `QueuePresentTexture`.

### Phase 6b Additions (21 Measured Render-Thread Procs from *Hollow Knight: Silksong* Thread 117)
- **Draw & Bindings:** `nvnCommandBufferDrawElementsBaseVertex`, `nvnCommandBufferBindVertexBuffers`, `nvnCommandBufferBindUniformBuffers`, `nvnCommandBufferUpdateUniformBuffer`, `nvnCommandBufferBindSeparateTexture`, `nvnCommandBufferBindSeparateSampler`, `nvnDeviceGetSeparateTextureHandle`, `nvnDeviceGetSeparateSamplerHandle`.
- **Pipeline & Dynamic State:** `nvnCommandBufferBindChannelMaskState` (wired to Vulkan `colorWriteMask`), `nvnCommandBufferBindMultisampleState`, `nvnMultisampleStateSetMultisampleEnable`, `nvnMultisampleStateSetSamples`, `nvnDepthStencilStateSetStencilTestEnable`, `nvnCommandBufferSetStencilRef`, `nvnCommandBufferSetStencilMask`, `nvnCommandBufferSetStencilValueMask`, `nvnPolygonStateSetPolygonMode`, `nvnPolygonStateSetPolygonOffsetEnables`, `nvnCommandBufferSetPolygonOffsetClamp`, `nvnCommandBufferSetDepthClamp`, `nvnCommandBufferSetConservativeRasterEnable`.
- **NVN Format Alignment & Multi-Stage Reflection:** Fixed `Format` depth enum values (`Depth16..Depth32FStencil8 = 50..54`, `BGRA8 = 108`, `BGRA8_SRGB = 109`), threaded shared `Shader::Backend::Bindings` across stages in `ProgramSetShaders` with per-stage `ReflectedBinding::stage` routing, and fixed `RendererVulkan::PresentDirectNvnImage` frame allocation via `present_manager.RecreateFrame(...)`.

### Phase 6a Additions (56 Measured Commercial Procs from *Hollow Knight: Silksong*)
- **Device & QueueBuilder:** `nvnDeviceSetWindowOriginMode`, `nvnDeviceSetDepthMode`, `nvnQueueBuilderSetFlags`, `nvnQueueBuilderSetCommandMemorySize`, `nvnQueueBuilderSetControlMemorySize`, `nvnQueueBuilderSetComputeMemorySize`, `nvnQueueBuilderSetCommandFlushThreshold`, full `nvnDeviceGetInteger` pnames (`0..39, 56, 62, 94`) including `device == NULL` version queries.
- **Buffers & Pools:** `nvnBufferGetMemoryPool`, `nvnBufferGetMemoryOffset`, `nvnBufferFlushMappedRange`, plus debug-label procs (`Queue`, `MemoryPool`, `Buffer`, `Texture`, `TexturePool`, `SamplerPool`, `Window`, `Program`).
- **Textures, TextureViews & Samplers:** `nvnTextureBuilderSetSize3D`, `nvnTextureBuilderSetSwizzle`, `nvnTextureBuilderSetDepthStencilMode`, `nvnTextureBuilderSetSamples`, `nvnTextureBuilderSetPackagedTextureLayout`, `nvnTextureBuilderGetZCullStorageSize`, `nvnTextureGetMemoryPool`, `nvnTextureGetMemoryOffset`, `nvnTextureGetTarget`, `nvnTextureGetFlags`, `nvnTextureGetFormat`, `nvnTextureGetLevels`, `nvnTextureGetSamples`, `nvnTextureGetStorageSize`, `nvnTextureGetZCullStorageSize`, `nvnTextureWriteTexels` (with mip bounds & BCn block-size upload), `nvnTextureViewSetDefaults/Levels/Layers/Target`, `nvnSamplerBuilderSetMaxAnisotropy/LodBias/Compare`, R16/RG16F/RGB565/RGB10A2/R11G11B10F/BC1–BC7 texture formats.
- **Window, State & CommandBuffer:** `nvnWindowBuilderSetNativeWindow/PresentInterval/NumActiveTextures`, `nvnWindowSetCrop`, `nvnWindowGetPresentInterval`, `nvnColorStateSetLogicOp`, `nvnChannelMaskStateSetDefaults/SetChannelMask`, `nvnMultisampleStateSetDefaults/SetAlphaToCoverageEnable`, `nvnCommandBufferSetMemoryCallback/Data/SetPointSize/RestoreZCullData/IsRecording`.
- **ABI Size Verification:** Shrunk state PODs to exact real Switch NVN byte sizes verified from live Silksong stack addresses (`BlendStatePod == 8 B`, `ColorStatePod == 4 B`, `ChannelMaskStatePod == 4 B`, `PolygonStatePod == 4 B`, `VertexAttribStatePod == 4 B`, `MultisampleStatePod <= 24 B`, `TextureViewPod <= 40 B`).

### Next Measured Missing Render-Thread Procs (19 from *Hollow Knight: Silksong* Thread 117)
`nvnCommandBufferDrawElementsBaseVertex`, `nvnCommandBufferBindVertexBuffers`, `nvnCommandBufferBindUniformBuffers`, `nvnCommandBufferUpdateUniformBuffer`, `nvnCommandBufferBindChannelMaskState`, `nvnCommandBufferBindMultisampleState`, `nvnMultisampleStateSetMultisampleEnable`, `nvnMultisampleStateSetSamples`, `nvnDepthStencilStateSetStencilTestEnable`, `nvnCommandBufferSetStencilRef`, `nvnCommandBufferSetStencilMask`, `nvnCommandBufferSetStencilValueMask`, `nvnPolygonStateSetPolygonMode`, `nvnPolygonStateSetPolygonOffsetEnables`, `nvnCommandBufferSetPolygonOffsetClamp`, `nvnCommandBufferSetDepthClamp`, `nvnCommandBufferSetConservativeRasterEnable`, `nvnDeviceGetSeparateTextureHandle`, `nvnDeviceGetSeparateSamplerHandle`.

## Bootstrap & Device
| Function | Status | Notes |
|---|---|---|
| `nvnBootstrapLoader` | `[P]` | Verified via ARM64 `BLR` -> trampoline `BRK #0` |
| `nvnDeviceGetProcAddress` | `[P]` | Unknown procs return `0` + log + increment `unsupported_proc_lookups` |
| `nvnDeviceBuilderSetDefaults` | `[P]` | Verified |
| `nvnDeviceBuilderSetFlags` | `[P]` | Verified |
| `nvnDeviceInitialize` | `[P]` | 16-byte tagged `OpaqueObjectHeader` |
| `nvnDeviceFinalize` | `[P]` | Clears guest magic; rejects use-after-finalize |
| `nvnDeviceGetInteger` | `[P]` | API version, UBO alignment, anisotropy |
| `nvnDeviceGetTextureHandle` | `[P]` | Standard Switch NVN `(tex_slot | (smp_slot << 20))` packing verified |

## Queue & Sync
| Function | Status | Notes |
|---|---|---|
| `nvnQueueBuilderSetDefaults` | `[P]` | Verified |
| `nvnQueueBuilderSetDevice` | `[P]` | Verified |
| `nvnQueueInitialize` | `[P]` | Global monotonic submission timeline |
| `nvnQueueFinalize` | `[P]` | Drains queue + deferred destruction |
| `nvnQueueSubmitCommands` | `[P]` | Direct Vulkan replay (bypasses `DmaPusher`/`Maxwell3D`) |
| `nvnQueueFlush` | `[P]` | Polls fences + reclaims safe deferred resources |
| `nvnQueueFinish` | `[P]` | Waits all in-flight fences + reclaims deferred resources |
| `nvnQueueFenceSync` | `[P]` | Stamps queue ID, generation, and global tick |
| `nvnQueueWaitSync` | `[P]` | Single-queue ordered / cross-queue wait |
| `nvnQueuePresentTexture` | `[P]` | Offscreen readback verified; live `PresentManager` hook is Phase 5 |
| `nvnSyncInitialize` | `[P]` | Verified |
| `nvnSyncFinalize` | `[P]` | Verified |
| `nvnSyncWait` | `[P]` | Infinite, 0-timeout, and finite `timeout_ns` timed `vkWaitForFences` |

## Memory Pools & Buffers
| Function | Status | Notes |
|---|---|---|
| `nvnMemoryPoolBuilderSetDefaults` | `[P]` | Verified |
| `nvnMemoryPoolBuilderSetDevice` | `[P]` | Verified |
| `nvnMemoryPoolBuilderSetStorage` | `[P]` | Verified |
| `nvnMemoryPoolBuilderSetFlags` | `[P]` | Verified |
| `nvnMemoryPoolInitialize` | `[P]` | Interval table `[gpu_base, gpu_base+size)`; 64 GiB cap |
| `nvnMemoryPoolFinalize` | `[P]` | Tick-deferred `vk::Buffer` destruction |
| `nvnMemoryPoolMap` | `[P]` | Returns guest CPU `VAddr` (never host ptr) |
| `nvnMemoryPoolFlushMappedRange` | `[P]` | Overflow-safe bounds check; verified with u64 wrap test |
| `nvnMemoryPoolInvalidateMappedRange` | `[P]` | Overflow-safe bounds check; verified via compute readback |
| `nvnMemoryPoolGetBufferAddress` | `[P]` | Distinct 64-bit GPU VA != guest VA |
| `nvnMemoryPoolGetSize` | `[P]` | Verified |
| `nvnMemoryPoolGetFlags` | `[P]` | Verified |
| `nvnBufferBuilderSetDefaults` | `[P]` | Verified |
| `nvnBufferBuilderSetDevice` | `[P]` | Verified |
| `nvnBufferBuilderSetStorage` | `[P]` | Verified |
| `nvnBufferInitialize` | `[P]` | Overflow-safe pool bounds + generation tracking |
| `nvnBufferFinalize` | `[P]` | Verified |
| `nvnBufferGetAddress` | `[P]` | Verified |
| `nvnBufferGetSize` | `[P]` | Verified |
| `nvnBufferMap` | `[P]` | Checks pool `alive` + `pool_generation` |

## Textures, Samplers & Windows
| Function | Status | Notes |
|---|---|---|
| `nvnTextureBuilderSetDefaults` | `[P]` | Verified |
| `nvnTextureBuilderSetDevice` | `[P]` | Verified |
| `nvnTextureBuilderSetTarget` | `[P]` | 2D verified; 3D/Array/Cubemap/MSAA are Phase 5 |
| `nvnTextureBuilderSetFormat` | `[P]` | RGBA8/BGRA8/RGBA16F/RGBA32F/D16/D32F/D24S8; BCn/ASTC are Phase 5 |
| `nvnTextureBuilderSetSize2D` | `[P]` | Capped at 16384×16384 |
| `nvnTextureBuilderSetLevels` | `[P]` | Verified |
| `nvnTextureBuilderSetFlags` | `[P]` | Verified |
| `nvnTextureBuilderSetStorage` | `[P]` | Verified |
| `nvnTextureBuilderGetStorageSize` | `[P]` | Verified |
| `nvnTextureBuilderGetStorageAlignment` | `[P]` | Verified |
| `nvnTextureInitialize` | `[P]` | Real `vk::Image` + `vk::ImageView` via `Vulkan::MemoryAllocator` |
| `nvnTextureFinalize` | `[P]` | Tick-deferred destruction |
| `nvnSamplerBuilderSetDefaults` | `[P]` | Verified |
| `nvnSamplerBuilderSetDevice` | `[P]` | Verified |
| `nvnSamplerBuilderSetMinMagFilter` | `[P]` | Verified |
| `nvnSamplerBuilderSetWrapMode` | `[P]` | Verified |
| `nvnSamplerInitialize` | `[P]` | Real `vk::Sampler` |
| `nvnSamplerFinalize` | `[P]` | Tick-deferred destruction |
| `nvnTexturePoolInitialize` | `[P]` | Verified (up to 65,536 descriptors) |
| `nvnTexturePoolFinalize` | `[P]` | Verified |
| `nvnTexturePoolRegisterTexture` | `[P]` | Verified |
| `nvnSamplerPoolInitialize` | `[P]` | Verified (up to 4,096 descriptors) |
| `nvnSamplerPoolFinalize` | `[P]` | Verified |
| `nvnSamplerPoolRegisterSampler` | `[P]` | Verified |
| `nvnWindowBuilderSetDefaults` | `[P]` | Verified |
| `nvnWindowBuilderSetDevice` | `[P]` | Verified |
| `nvnWindowBuilderSetTextures` | `[P]` | Verified |
| `nvnWindowInitialize` | `[P]` | Verified |
| `nvnWindowFinalize` | `[P]` | Verified |
| `nvnWindowAcquireTexture` | `[P]` | Round-robin slot acquisition + sync stamping |

## Programs & State Objects
| Function | Status | Notes |
|---|---|---|
| `nvnProgramInitialize` | `[P]` | Verified |
| `nvnProgramFinalize` | `[P]` | Tick-deferred shader module destruction |
| `nvnProgramSetShaders` | `[P]` | Validated SPIR-V (`"DSPV"`) + Maxwell binary -> `shader_recompiler` -> SPIR-V (`"MXWL"`) verified |
| `nvnBlendStateSetDefaults` | `[P]` | Verified |
| `nvnBlendStateSetBlendTarget` | `[P]` | Verified |
| `nvnBlendStateSetBlendFunc` | `[P]` | Verified (`SrcAlpha` / `OneMinusSrcAlpha`) |
| `nvnBlendStateSetBlendEquation` | `[P]` | Verified |
| `nvnColorStateSetDefaults` | `[P]` | Verified |
| `nvnColorStateSetBlendEnable` | `[P]` | Verified |
| `nvnDepthStencilStateSetDefaults` | `[P]` | Verified |
| `nvnDepthStencilStateSetDepthTestEnable` | `[P]` | Verified with dirty-upper-bits narrow bool test |
| `nvnDepthStencilStateSetDepthWriteEnable` | `[P]` | Verified |
| `nvnDepthStencilStateSetDepthFunc` | `[P]` | Verified (`CompareFunc::Less`) |
| `nvnPolygonStateSetDefaults` | `[P]` | Verified |
| `nvnPolygonStateSetCullFace` | `[P]` | Verified |
| `nvnPolygonStateSetFrontFace` | `[P]` | Verified |
| `nvnVertexAttribStateSetDefaults` | `[P]` | Verified |
| `nvnVertexAttribStateSetFormat` | `[P]` | Verified (`RGB32F`, `RGBA32F`, `RG32F`) |
| `nvnVertexAttribStateSetStreamIndex` | `[P]` | Verified |
| `nvnVertexStreamStateSetDefaults` | `[P]` | Verified |
| `nvnVertexStreamStateSetStride` | `[P]` | Verified |

## Command Buffer Recording
| Function | Status | Notes |
|---|---|---|
| `nvnCommandBufferInitialize` | `[P]` | Verified |
| `nvnCommandBufferFinalize` | `[P]` | Verified |
| `nvnCommandBufferAddCommandMemory` | `[P]` | Accounting only (host token stream) |
| `nvnCommandBufferAddControlMemory` | `[P]` | Accounting only (host token stream) |
| `nvnCommandBufferBeginRecording` | `[P]` | Verified |
| `nvnCommandBufferEndRecording` | `[P]` | Returns 64-bit `NVNcommandHandle` |
| `nvnCommandBufferSetRenderTargets` | `[P]` | MRT up to 4 color attachments + Depth supported |
| `nvnCommandBufferSetViewport` | `[P]` | Verified |
| `nvnCommandBufferSetScissor` | `[P]` | Verified |
| `nvnCommandBufferClearColor` | `[P]` | Verified (attachment 0) |
| `nvnCommandBufferClearDepthStencil` | `[P]` | Verified (`s0` float arg + `depth_mask`/`stencil_mask`) |
| `nvnCommandBufferBindProgram` | `[P]` | Graphics & Compute verified |
| `nvnCommandBufferBindVertexAttribState` | `[P]` | Signed count validation + verified |
| `nvnCommandBufferBindVertexStreamState` | `[P]` | Signed count validation + verified |
| `nvnCommandBufferBindVertexBuffer` | `[P]` | Interval-table resolved |
| `nvnCommandBufferBindUniformBuffer` | `[P]` | Binding 0 verified; multi-slot/per-stage bindings are Phase 5 |
| `nvnCommandBufferBindStorageBuffer` | `[P]` | Binding 2 verified via compute SSBO test |
| `nvnCommandBufferBindTexture` | `[P]` | Standard 4-arg packed `NVNtextureHandle` (via pools) + direct bind verified |
| `nvnCommandBufferSetTexturePool` | `[P]` | Verified |
| `nvnCommandBufferSetSamplerPool` | `[P]` | Verified |
| `nvnCommandBufferBindBlendState` | `[P]` | Verified |
| `nvnCommandBufferBindColorState` | `[P]` | Verified |
| `nvnCommandBufferBindDepthStencilState` | `[P]` | Verified |
| `nvnCommandBufferBindPolygonState` | `[P]` | Verified |
| `nvnCommandBufferDrawArrays` | `[P]` | Verified (positive count/first guard) |
| `nvnCommandBufferDrawElements` | `[P]` | Verified (U16 indexed quad + positive count guard) |
| `nvnCommandBufferCopyBufferToTexture` | `[P]` | Verified (2×2 RGBA8 checkerboard + bounds check) |
| `nvnCommandBufferCopyBufferToBuffer` | `[P]` | Verified (64×u32 GPU copy before compute) |
| `nvnCommandBufferBarrier` | `[P]` | Verified (`ALL_COMMANDS` memory barrier) |
| `nvnCommandBufferDispatchCompute` | `[P]` | Verified (64-invocation SSBO compute shader) |
