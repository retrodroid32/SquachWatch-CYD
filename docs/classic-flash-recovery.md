# Classic CYD flash recovery — acceptance criteria

Baseline: R16.1.14 exact CI job 141019931080. Candidate parent: 7b01279ff07d3b6af88d9334e1488b3d7954963c.

The firmware must recover at least 65,536 bytes on **each** of the six classic CYD normal/FAST profiles, using final firmware.bin sizes, not ELF estimates. Both OTA slots, NVS, the raw BlackBox Events area, coredump, all board pin assignments, all feature defines, and the existing 8,192-byte mandatory reserve remain unchanged.

Candidate A enables whole-program link-time optimization on the six profiles only. Other profiles retain their prior flags. No detector, radio, UI, outfit, background, GPS, SD, mesh or security feature is removed. Actual firmware matrix, host tests, emulator and final size gate must pass. Link-time optimization is experimental until device boot, display timing, radio, OTA, and hardware regression testing pass. Do not merge or promote if the gate fails.

No LAB publication request is changed on this candidate branch. The authoritative cumulative branch may finish its current release without cancellation. Candidate CI artifact is for validation only.


## CI 1232 correction
Build 1232 failed before measuring sizes: plain binutils reported that LTO objects needed a plugin, then FreeRTOS could not resolve app_main. Candidate B uses fat LTO objects, GCC-aware archive tools and explicit final LINKFLAGS. Existing 64 KiB gate remains mandatory. No partition or feature changes.


## CI 1233 correction
All targets linked but no flash recovery occurred; ILI9341 FAST had 8,176 bytes free and failed the unchanged 8,192-byte OTA gate. The printed flags contained -fno-lto and the plugin probe returned an unresolved filename. Candidate C removes the conflicting flag, explicitly uses the C++ linker driver, refuses a missing plugin, restores only the exact same checksum-verified Espressif toolchain version in Linux CI when necessary, and requires a real slim-object archive/link smoke test. Neither the 64 KiB gate nor the OTA gate is relaxed.


## CI 1234 correction
The checksum verified, but the preflight exited without identifying the failing command. Candidate D locates the actual compiler executable and plugin rather than assuming archive layout or trusting a basename-only GCC probe; it uses explicit plugin-aware binutils and compiler search prefixes, and fails with command-level diagnostics if unavailable. The tightest classic variant is compiled and measured before spending time on all remaining boards. Full unchanged recovery and OTA gates still apply.

## Verified candidate and cumulative integration
Build 1235 (141055370835), candidate 0c9e8c9a2c4770abedb6151f79ad8f5228da319d, passed all six targets: recovery 75,968–77,360 bytes, available 84,384–86,320 bytes; exact dual OTA partition and 8,192 byte safety checks passed. Cumulative integration retains the Freenove frame-row optimization and adds identical toolchain preflight and measured size gate to the release build. Hardware boot, scanning, animation, SD and OTA checks remain required. Source integration is not a PR merge.
