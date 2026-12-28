# Dekubi Ally v3.0.6 Updates preview

This local test build uses the Fritchii v6.5 core. It requires the existing Dekubi Ally runtime and graphics libraries. Keep the installed copy and personal data separate. This preview has not been cleared for deployment.

## Changes

- The NUP loader preserves embedded control metadata, selects matching add-ons and exposes their files to the running game. Display-version edits can override the displayed value without rewriting the embedded control record.
- The loader rejects compressed NSO segments with missing or incorrectly sized ZBIC output.
- Closed eShop requests and asynchronous play-report requests now receive compatibility responses. The play-report service reports resource exhaustion if it cannot create an event.
- Shader translation handles empty texture slots in Ocarina of Time and Pokémon Legends Z-A. A Mario Kart World water correction targets a specific shader. Cleared geometry skip registers in Donkey Kong Bananza no longer request invalid stage inputs.
- Frame-time recording can exit before the first five frames without copying an invalid range.

## Validation and limits

Clang 22.1.8 and Ninja built the Windows Release targets offline. All four CTest suites passed. The host skipped the nonportable directory test and a file symlink test. The optional NX converter remains unavailable until the pinned nxformat artifact can be verified. The bundled NX reader is present.

Castle Town and Mario Kart World Free Roam launched in isolated profiles. Frame-time spikes remain under investigation. Mario Kart World was a loose dump with missing control metadata. Water rendering, AMD behavior and extended gameplay still need validation.

## Source scope

Source adaptations are listed in credits.md. The Eglantine daily and NX2, Lichii nightly and NX2, Fritchii v6.5 and NX2, and Selevet main and Performance 9 archives overlap. Existing Dekubi graphics settings, neural rendering, UI and game presets remain in place. Further source comparison is pending. Neither MKW-THWOMP 0.4.0 nor main can replace the emulator runtime directly. No donor executables, game content or shader packs are included.
