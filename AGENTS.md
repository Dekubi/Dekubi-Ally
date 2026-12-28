# AGENTS.md - AI Handoff & Project Guide for Dekubi Ally

## Paused 2026-12-26

- HEAD `bc9f525d0` (v3.0.6). No Dekubi, CMake, Ninja, clang-cl or lld-link process was running at handoff.
- `test-ninja/bin/dekubi.exe` and `Dekubi_Ally/dekubi.exe` both show Dec 22 at 10:59:55 AM. `.build.log` ends at linking (12/13). Build completion, binary equivalence and runtime behavior remain unverified.
- Git flagged `src/shader_recompiler/ir_opt/global_memory_to_storage_buffer_pass.cpp`, but the unstaged source diff showed only an LF/CRLF warning. Recheck staged and unstaged changes before editing. Preserve existing docs, config, patch, release files and user data.
- Resume by checking Git status and the build instructions in `.agents/REFERENCE.md`. If validating the build, record the exit code and test results before deployment.

Read on demand (not needed for every task):
- `.agents/REFERENCE.md`: folder layout, build and deploy commands, past code solutions.
- `.agents/archive/2026-11-22-status.md`: status snapshot and completed milestones.
- `CLAUDE.md`, `.claude/ARCHITECTURE_MAP.md`: Dekubi features (frame rate modes, upscalers, UI, SCSKiller).

## 5. Strict Project Rules & Constraints
1. **Clang Only:** Always use Clang 22.1.8 (`clang-cl.exe`) with Ninja. MSVC (`cl.exe`) is forbidden.
2. **Never Touch `dekubi.exe.v115`:** This is the baseline golden backup.
3. **Branding & Credits Policy:** Keep primary product branding as **Dekubi Ally**, with explicit credit to **Fritchii v6.5** for the core engine (per user request).
4. **Preserve Custom Features:**
   - Multi-vendor Frame Gen suite: XeSS-FG (`libxess_fg.dll`), FSR 3.1 (`ffx_framegeneration_x64.dll`), DLSS-G, LSFG (Lossless Scaling Frame Gen), and Apex Neural Rendering (`ANR-FG`).
   - Custom DLSS 4 / DLSS 5 Neural Rendering (`nvngx_dlssnr.dll`) version selector (`nvidia_dlss_version`) housed cleanly inside the Upscaler dropdown container.
   - Native Intel XeSS 3.0.2 Vulkan temporal upscaler (`vk_xess_upscaler.cpp` + `user/xess/libxess.dll`), dedicated **PSSR (FSR 4 INT8 Vulkan)** (`OotAntiAliasing::Pssr` via `user/fidelityfx/amd_fidelityfx_upscaler_vk.dll` + native `vk_pssr_upscaler.cpp` fallback), separate normal **AMD FSR 4**, and dedicated Vulkan PSSR window shader (`present_pssr.frag`).
   - Unified **Upscaler quality** presets (`Native / Quality / Balanced / Performance / Ultra Performance`) shared across all temporal upscalers.
   - Automatic SCSKiller on game launch (`RunScsKillerOnGameLaunch`).
   - In-game Mod Menu (`F2` / UI toggle + `Mod Menu (built-in)` at `main+0x3C46C70`).
   - Dekubi-green Performance Overlay (`#00E676`).
   - Borderless Fullscreen Taskbar fix (`F11`).
   - Target Device Tier Auto-Tuning (`device_tier.cpp`) + Linux DMI & zero-page trimming.
5. **Always Sandbox Bypass for External Paths / Builds:** Use `BypassSandbox: true` for build commands, git operations, and accessing `C:\Users\User\Games`.
