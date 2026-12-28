# Dekubi Ally

**Core engine — [Fritchii v6.5](https://github.com/Frizti/Fritchii)** by Frizti and contributors.
Thanks to the yuzu, Eden, Eglantine and Lichii teams and their contributors for the emulator code on which this project builds.

## Game optimizations

- [Eglantine Community](https://github.com/Eglantine-Community/Eglantine) and [Djihads80](https://github.com/Djihads80/Eglantine) — Switch 2 font services and per-game recommendations from the 2026-12-26 daily source, adapted to Dekubi Ally's session settings and temporal upscalers.
- [Lichii](https://github.com/zortos293/Lichii) by zortos293 and contributors — GPU timestamp selection, clock latching, regression tests, and guidance on reactive flushing and CPU invalidation.
- Selevet Eglantine contributors — Performance 9 controls for the optional Ocarina of Time fog, exposure and bloom workaround, based on [zortos293/Eglantine](https://github.com/zortos293/Eglantine).
- Eglantine and Eden Emulator Project contributors — closed eShop applet response adapted from the Eglantine NX2 source.
- Eglantine and Eden Emulator Project contributors — prepo:u 10500 async stub adapted from the Eglantine NX2 source.
- Eglantine Emulator Project contributors — NSO ZBIC decompression length check adapted from the Eglantine NX2 source.
- Eglantine daily and Lichii nightly contributors (Eglantine and Eden Emulator Projects) — NUP add-on selection, RomFS mounting, add-on enumeration, control metadata and version handling.
- Lichii contributors — Mario Kart World wave shader fallback. Thanks also to Eglantine and Lichii contributors for handling unbound texture descriptors in Pokémon Legends Z-A and Ocarina of Time.
- Lichii contributors — geometry shader input filtering for cleared passthrough registers in Donkey Kong Bananza.
- Selevet Eglantine contributors — shared conditional scopes during shader address tracking for large compute shaders such as Kirby Air Riders.
- Lichii nightly contributors — experimental Vulkan submission at render pass boundaries and submission policy tests.
- Lichii nightly contributors — learned read-back pages and early-copy verification design. Dekubi Ally's experimental lookahead uses one ordinary fence download per prediction and keeps guest read traps active.
- Lichii nightly contributors — NSP discovery error handling when a content header cannot be read.
- Lichii NX2 contributors — mixed-sample color aliases, destination pixel extents for MSAA copies and invalidation of cached resolve images, adapted to Dekubi Ally's texture cache.
- Lichii nightly contributors — lock-free segmented query cache slots (`StableSlots`), non-overlapping query buffer copies, indirect dispatch buffer usage tracking, Vulkan wait-stall logging, driver push-descriptor policy, `EvictionAge` texture cache retention, Fermi2D bounds/empty-surface guards, SSE4.1 SIMD BC1/BC3 compression (based on `stb_dxt` by Fabian "ryg" Giesen), shader shared-memory bounds and warp-order passes, divergence-based conditional barrier pass, `ImageAtomic*` pixel-state rescaling, handle-search depth cuts, typeless storage read formats, cooperative matrix HMMA register chaining/padding/8x8x8 fallback, dynamic audio sink queue limits, REV16 biquad filter crossfade, NX2 Sysmix 5.1/multi-block refill, audio renderer and Opus bounds hardening, `nvhost_ctrl` shutdown/callback lifetime fixes, `HostWaitMargin` and `GuestNsToHostNs` overflow guards, and `KAddressArbiter` 64-bit address-wrap checks.
- Eglantine daily contributors (Eglantine and Eden Emulator Projects) — disabled duplicate color attachment aliasing (`DisabledColorAliases`), `EGLANTINE_SSBO_ALIGN_FIX` shader alignment gate, owner-keyed `AudioManager` registration and renderer session leak fix, 30 ms reflected-tail `OutputUnderrun` concealment, `ns` 23.x firmware `qlaunch` stubs (3250/3251/3254), Switch 2 controller icon glyph merging (`font_merge`), and streaming SHA-256 verification for NUP extraction.
- Selevet Eglantine contributors — per-frame texture cache GC time budget (`EDEN_NX2_TC_GC_BUDGET_US`) and AMD proprietary Windows driver Switch 2 pipeline compilation serialization (`EDEN_NX2_AMD_PARALLEL_PIPELINES`).

## Other projects consulted

Thanks to SteelTemple / STS78721 for [MKW-THWOMP](https://github.com/STS78721/MKW-THWOMP) and Adrià for [mkw-recomp](https://github.com/adriadam10/mkw-recomp). Their native recompilation projects use a separate runtime. This build does not include their game binaries or shader packs; Dekubi Ally includes a clean-room NVIDIA `EmitIAbs32` SPIR-V workaround inspired by MKW-THWOMP 0.3.5's driver fault findings.

MKW-THWOMP 0.4.0 by SteelTemple / STS78721 and contributors informed Dekubi Ally’s Vulkan Anti-Lag 2 and Reflex integration, Ultra Quality mode selection, separate detection of Neural Rendering models and generated-frame accounting. The optional optical-flow paths adapt the patch matching and subpixel refinement from `fg_flow.comp` and the motion selection and disocclusion handling from `fg_synth.comp`. Credit also goes to the SkyboundTotk frame-generation work acknowledged by MKW-THWOMP.

The MKW-THWOMP 0.4.0 and main sources also provided the basis for the optional AMD Vulkan frame-generation dispatch, Intel XeSS-FG / XeLL bridge, Streamline DLSS-G pairing, NGX Neural Rendering codec, late frame reprojection and multi-level flow. The Intel bridge adapts `vk_xefg.cpp`. The pyramid adapts `vk_framegen.c`, `fg_luma.comp`, `fg_flow.comp` and `fg_median.comp`. Thanks to SteelTemple / STS78721 and the contributors to MKW-THWOMP, Adrià and NotRexed (SkyboundTotk). See the [MIT notices](externals/mkw-thwomp/LICENSE).

AMD provides the [FidelityFX frame-generation headers](externals/ffx-api/framegeneration/LICENSE.md). Intel provides the [XeSS-FG headers](externals/xess/include/xess_fg/LICENSE-INTEL-XESS-SDK.txt). The NVIDIA integrations use the local Streamline and NGX SDK interfaces. The providers and their runtimes remain subject to their respective licenses.

The original authors retain their copyrights. See the SPDX notices in the source files and [LICENSE.txt](LICENSE.txt) for license terms.
