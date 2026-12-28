# Dekubi Ally skills, MCP and plugins

Read AGENTS.md and NEXT-SESSION.txt before development. This inventory grants no permissions. Keep the usage checkpoint in force.

## 2026-12-28 15:18 local — offline test environment

No new skills, plugins or MCP servers. The requested usage skill was unavailable. Both windows were checked directly with Codex get_usage_limits. Follow the complete usage rules in NEXT-SESSION.txt.

The top-level CTest fixtures also compile small zlib consumers. Initialize the Windows SDK with the same vcvars64.bat used by %TEMP%\DekubiRestore\ninjamerge.ps1. Keep LLVM 22.1.8, CMake and Ninja first on PATH. Set CC and CXX to C:\Program Files\LLVM\bin\clang-cl.exe and CMAKE_GENERATOR to Ninja. Use the local .cache/cpm source cache and fully disconnected mode. Set CMAKE_PREFIX_PATH to the absolute path of .cache/merge306/offlinepad972e/zlib-test-install (build dependency only), and LINK to /DEFAULTLIB:"C:\Program Files\LLVM\lib\clang\22\lib\windows\clang_rt.profile-x86_64.lib". Keep these settings process-local. Run ctest --test-dir .cache/merge306 -V --no-tests=error. The focused zlib rerun passed 12/12 with this environment. Repeat the entire suite after usage resets.

Retain the trust checks below. The installed custom PSSR module did not establish an embedded signature. Use native fallback unless a signed compatible module is available. Check the new hardware paths independently of model selection or SDK loading.

## 2026-12-28 offline QA notes

The owner requires all remaining compatible merges before further testing. No new skill, plugin or MCP server was installed. Once the merge is complete, use fresh isolated profiles only. Validate NVIDIA modules with offline cache-only WinVerifyTrust and the signer name, then check the loaded module paths in the isolated process. Local trust checks do not establish current revocation status. The 09:11 checkpoint records the rejected helpers and the local signed Streamline source. Never copy rejected modules into QA or a package. Remove only known disposable copies after the test process exits. Leave installed modules and user data alone.

## Project skills

| Skill | Scope | Status |
| --- | --- | --- |
| [Dekubi Poteto mode](.agents/skills/dekubi-poteto/SKILL.md) | Concise investigation, small changes, reproducible checks | Local Markdown only. Invoke explicitly with `$dekubi-poteto`. |
| [Poteto mode by poteto, Cursor pstack](https://github.com/cursor/plugins/blob/3f7f415a493a0d5d42c8a178469f0146e8e7f6a1/pstack/skills/poteto-mode/SKILL.md) | Upstream reference for the local workflow | Reference only. The entry point delegates to other skills, workers and plugins. The accompanying scripts and dependencies have not been audited or installed. |
| stop-at-usage-limit | Five-hour and weekly usage checks | Absent at last check. Use the built-in Codex usage reader and follow NEXT-SESSION.txt. |

The repository also lists Explore, cpp-worker, gpu-architect and tester under `.codex/agents`. These are agent configurations. Use them only when delegation is authorized.

## MCP and plugins

The project configuration in `.codex/config.toml` declared no MCP servers or plugins at review time. This check does not cover machine-wide settings.

| Task | Preferred tool | Access boundary |
| --- | --- | --- |
| Usage checkpoint | Built-in Codex usage reader | Read percentages only. Keep account details private. |
| Source and build diagnostics | Local Git, ripgrep, clang-cl 22.1.8, Ninja and CTest | No external server required. Keep game profiles and private logs out of shared output. |
| Optional GitHub integration | Official GitHub MCP server, if separately reviewed | Limit to read-only repository metadata and issues. Keep publishing and write actions disabled. |
| Runtime verification | Local test process and logs | Isolate profiles. Do not send saves, keys, dumps or screenshots to a plugin. |

Before enabling a third-party tool, pin a release or commit, verify its publisher, inspect startup commands, scripts, dependencies, hooks and network destinations, then test with synthetic files in an isolated workspace. Reject unnecessary credentials, broad filesystem access and automatic uploads. Recheck on updates.

## First task after the usage reset

Status — pending. Finish this audit and record results here before resuming emulator development.

1. Check both usage windows. Search online for maintained skills, MCP servers and plugins for usage management, C++ and Vulkan debugging, shader validation, GPU and memory profiling, repeatable gameplay benchmarks, upstream comparisons, dependency review and release packaging. Compare each with the tools already available.
2. Prefer primary repositories. Check publisher identity, maintenance history, licenses, security advisories, release provenance and integrity. Pin the exact version or commit. Review all instructions, scripts, hooks, executable downloads, dependencies, update mechanisms and requested permissions before execution.
3. Reject unverified artifacts, hidden instructions, unnecessary privileges, unbounded file access and unexplained network or telemetry behavior. Keep credentials, keys, saves, game files and private logs out of tests. Leave uncertain candidates uninstalled.
4. Install only useful candidates that pass review. Prefer reversible project-local configuration and minimum permissions. Test using synthetic data in isolation. Verify actual file and network access, startup behavior and rollback. Disable or remove unsuccessful additions.
5. Record each decision here with source links, pinned revision, evidence, permissions, risks, test outcomes, installation scope and removal steps. Distinguish reviewed, rejected, deferred and installed tools. Report gaps honestly. No installation quota applies.
## 2026-12-26 preliminary screening (direct desktop session)
Status: pending. These are discovery notes, not security approval or a completed audit. No new tool was downloaded, installed, enabled or tested.
- RenderDoc MCP: https://github.com/JiaboLi-GitHub/renderdoc-mcp. Third-party MIT project; repository displayed v0.3.1 and describes 59 RenderDoc replay tools. Deferred: source, startup scripts, dependencies, network behavior and capture-data exposure remain unaudited; no pinned artifact or isolation test.
- CppStudio: https://github.com/tarkansarim/CppStudio. Unlicense; Codex/Claude Vulkan-first skill package with validation hooks and rollout scripts. Deferred: not directly usable by this desktop-control session; scripts, dependencies and permissions remain unaudited.
- GitHub MCP Server: https://github.com/github/github-mcp-server. Official GitHub project, MIT; repository displayed release 2.4.2. Deferred: local Git covers current work; authentication, tool scopes and potential write access require separate review. No credentials configured.
RenderDoc MCP v0.3.1 install-codex.ps1 was read: default install writes Codex home/config and user PATH; Force removes existing targets. SkipPathUpdate exists. The release binaries and runtime remain unaudited, so it is not cleared for installation.
CppStudio routes to many modules, which remain unaudited. No candidate cleared this pass; continue with existing tools. Future integration review remains pending.

## 2026-12-26 local global skill copies
At the user's request, copied the standalone dekubi-poteto skill to C:\Users\User\.claude\skills\dekubi-poteto and C:\Users\User\.agents\skills\dekubi-poteto. The latter is the documented user location for Codex and a cross-tool user location for Gemini CLI and Antigravity. The original project skill remains. Codex may show both copies; Gemini workspace precedence may apply. Files were verified present, but discovery and invocation were not tested in the apps. These are local machine skills, not remote/cloud installations. No MCP or plugin was installed.
## 2026-12-27 offline audit disposition

The owner handles all internet research through Gemini. No remote requests, third-party installations or tool activation in this pass. The 2026-12-26 links and reported versions above are discovery references. No new candidate qualifies for installation on local evidence.

- Keep the existing standalone Dekubi Poteto workflow. Project and both user copies have identical SHA-256 384D9C9E205A6ECAAE66100F924E93FF330907C8850E68C314C0053E6963A59C. Reviewed the Markdown instructions, which require no executable, network, credential or hook. Avoid duplicate installs. To retire a copy, remove only its named skill directory from the corresponding scope after checking for edits.
- Defer Cursor pstack and CppStudio. The dependent worker instructions, hooks, scripts and transitive packages have no verified local release. Reject the previously screened RenderDoc MCP installer defaults for this workspace because of global writes and capture exposure. Defer official GitHub MCP because repository credentials and write scopes are unnecessary for local comparison.
- Keep the built-in usage reader, local Git, LLVM, Ninja, CTest and installed Vulkan SDK tools. No additional usage, benchmark, review or packaging plugin has passed review. No new permissions or uninstall steps apply.
- Before reconsidering, require owner-supplied public source snapshots and version provenance, audit advisories, dependency locks, startup, update, credential and telemetry paths, then test least-privilege operation and removal with synthetic data. Online checks and isolated candidate execution remain outstanding.

## 2026-12-27 offline QA tools

The built-in Codex usage reader returned both 300-minute and 10,080-minute windows. The named stop-at-usage-limit skill was unavailable. Follow the checkpoint instructions in NEXT-SESSION.txt. Existing Clang-Tidy 22.1.8 ran against the Ninja compilation database in .cache/merge306. No additional skill, plugin or server was installed.

Set DEKUBI_DISABLE_LOG_SHARING=1 and DEKUBI_DISABLE_STREAMLINE_OTA=1 in the isolated test process. The first flag blocks automatic sharing and, from 74ce6adc5, first-run consent prompts. The second omits Streamline's plugin update flags. Disable update checks separately. None of these flags provide system-wide network isolation. Close the test copy to remove process-only overrides.

## 2026-12-28 offline test tools

No third-party installations. The isolated SDL capability probe used cached SDL3, clang-cl 22.1.8 and Ninja. It found Guide and North bindings. Physical input still needs a hardware check. WinVerifyTrust with cache-only retrieval checked the four local NVIDIA Streamline 2.14.16 plugin signatures. Online revocation status was not checked. No plugin was deployed.

Run the four project suites with ctest --test-dir .cache/merge306/src/tests -V. Root CTest additionally discovers zlib tests. These needed the SDK environment, zlib_static_example, infcover linked with the LLVM profile runtime and a separate offline zlib 1.3.2 static install on CMAKE_PREFIX_PATH. All 19 passed with this fixture. The probe and dependency fixture live under .cache/merge306/offlinepad972e. To retire them after testing, remove only that isolated directory after checking its contents. No persistent environment changes.
