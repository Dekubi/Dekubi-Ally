# Dekubi Ally 3.0.6 local QA candidate

Core engine credit goes to Fritchii v6.5. Source commit 3851a4dc3b9d850ab79ebfe228f088f3b9f11280 on compute-stalls.

**Deployment on hold.** This archive contains the test executable, credits, licenses, notes and checksums. Use an isolated runtime. Vendor libraries, game content and profiles are excluded.

- Validate render query predictions against renderer state, resolve deferred targets in order and prevent guest signals from overtaking pending reports. Keep OneFollower checks enabled.
- Recognize padded FidelityFX INT8 names and supply separate inverted depth for Vulkan PSSR. Preserve native fallback. Report optical flow when selected frame generation falls back.
- Clang 22.1.8 and Ninja offline build passed. Four CTest suites passed with 1,061 tests passed and two skipped.
- Outdoor Castle Town reproduced synchronization violations even with both options off. Corrected runs had zero recorded violations. PSSR 4.1.1 passed its output check. LSFG selection submitted generated frames through optical flow. Native LSFG and distinct neural output remain unverified.
- On RTX 3060, XeSS and FSR 3.1 evaluated. AMD FSR 4 fell back to 3.1. DLSS 4 and 5 required additional local plugins in the test profiles.
- Mario Bros. Circuit handheld driving samples on Ryzen 5600G and RTX 3060 averaged 19.75 FPS cold and 21.09 / 31.17 FPS warm. Warm p95 frame times were 78.74 / 49.23 ms. Steering and routes varied. No improvement established. Compare with the earlier source using identical inputs and caches before release.
