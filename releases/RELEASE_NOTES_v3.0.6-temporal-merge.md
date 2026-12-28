# Dekubi Ally 3.0.6 — local temporal rendering integration

This is a source integration record. It makes no claim about availability, frame rate, quality, stability or deployment. Fritchii v6.5 remains the core engine. See [credits](../credits.md).

## Local archive coverage

- Eglantine daily 20261226 and NX2, Fritchii v6.5 and NX2, Lichii nightly and NX2, and Selevet Eglantine main and Performance 9 were covered by the [earlier compatibility merge](RELEASE_NOTES_v3.0.6-updates-merge.md), commit `13e1225dc36cc182fb5254e8ad5d54a29f3b2885` and its predecessors. Retain Dekubi's own cache policies, readback ordering, OneFollower diagnostics, QMD prediction, UI and per-game settings where implementations diverge. These archives do not provide the owner's separate Gemini work or the unreleased Fritchii v7 renderer.
- MKW-THWOMP 0.4.0 and main each contain 806 files under their archive roots. The source comparison found differences only in `runtime/shaders/README.md` and `tools/docs/check.py`. Apply the runtime changes once. Keep the earlier 0.3.5 driver workaround. Windows distribution and portable standalone archives are excluded from source integration. No donor executables, libraries, game files, generated patches or precompiled shaders are installed.
- The recompiled title supplies native NVN2 callbacks, engine-owned GPU resources, fixed game addresses, camera matrices and separate HUD planes. Dekubi receives emulated commands, renders through Vulkan and may only have a final composited image. Direct replacement of those callbacks, hooking game functions, taking ownership of the guest queue or importing the TKSPACK1 shader collection would assume resources Dekubi does not own. The title-specific online services, game patches, input mappings, saves and packaging scripts do not transfer. The owner's separate Direct NVN implementation is absent from this workspace.

## Opt-in renderer paths

Existing defaults are retained. Environment variables are read at startup. Requested modes are distinct from observed generated presents.

| Switch | Implementation and limits |
| --- | --- |
| `DEKUBI_NATIVE_FG=1` with FSR 3 | Signed FidelityFX Vulkan loader and frame-generation provider, PrepareV2 and one interpolation dispatch for 2×. Dekubi presents the intermediate in order through its existing WSI. No takeover by the donor swapchain or DX12-only FSR DLL. |
| Same switch with XeSS-FG | Signed Intel XeFG and XeLL on Windows. Match the adapter by LUID, use imported D3D12 shared images and timeline fences, drain Vulkan presentation before switching, and request actual present status. Requires compatible hardware, extensions and native window. |
| Same switch with DLSS-G | Request Streamline FG, Reflex and PCL independently of the upscaler selection. Reserve additional queues after Dekubi's own queues, use frame tags and synchronous present ownership. Requires signed plugins and supported feature requirements. Optical-flow-only queue requirements are unsupported. No fabricated HUD or camera transform data from game addresses. |
| `DEKUBI_DLSS_NR=1` | Only with DLSS 5, a separately verified NR module, initialized NGX, positive NR capability and a compatible render target. A selected model name or an SR dispatch cannot establish NR execution. Keep the original scene on failure. |
| `DEKUBI_FRAME_WARP=1` | Apply bounded late stick-based reprojection where a coherent pre-HUD scene and depth exist. It is an approximation and does not replace guest input or camera simulation. |
| `DEKUBI_FG_SYNTHESIS=1/2/3` | Alternative matching, neighborhood and subpixel refinement, or three luma levels with coarse-to-fine search and median filtering. The third mode uses full-pixel vectors on a padded block grid. Retain dense flow when unavailable. |
| `DEKUBI_ANTILAG2=1` or `DEKUBI_REFLEX=1/2` | Host-side AMD markers or NVIDIA Vulkan pacing and submit/present markers, subject to device support. Guest input sampling is asynchronous. |
| `DEKUBI_PREWARM_TITLE` | Exactly 16 hex digits matching the running title. Use only the local pipeline cache. Admit at most 64 extra pipelines on integrated GPUs or 256 on discrete GPUs with a 1 GiB heap reserve and an estimated 1 MiB allowance per pipeline. Keep normal eviction and skip this supplement when there is no budget data. |

Only eligible temporal passes supply snapshots of depth and motion. Missing, repeated or mismatched inputs cause fallback. The original optical interpolation, LSFG, hitch gate, FIFO policy and frame pacer remain available. Native operations require independent hardware validation. Signed module checks use the local trust cache. No online revocation check is performed. A previously installed unsigned custom upscaler must use the native PSSR fallback.

## Release gates

Review the new device and queue lifetimes, model loading, shader layouts and error recovery. Rebuild offline with Clang 22.1.8 and Ninja, run all four suites plus extended cases, and verify fresh-profile gameplay and restart. Compare matched active driving, original and generated frame counts, shutdown diagnostics and memory use. Validate features on supported hardware. Package only tested output with notices and per-entry and archive hashes. Keep deployment held until stability is established.
