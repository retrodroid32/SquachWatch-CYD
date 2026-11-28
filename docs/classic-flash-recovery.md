# Classic CYD flash recovery — acceptance criteria

Baseline: R16.1.14 exact CI job 141019931080. Candidate parent: 7b01279ff07d3b6af88d9334e1488b3d7954963c.

The firmware must recover at least 65,536 bytes on **each** of the six classic CYD normal/FAST profiles, using final firmware.bin sizes, not ELF estimates. Both OTA slots, NVS, the raw BlackBox Events area, coredump, all board pin assignments, all feature defines, and the existing 8,192-byte mandatory reserve remain unchanged.

Candidate A enables whole-program link-time optimization on the six profiles only. Other profiles retain their prior flags. No detector, radio, UI, outfit, background, GPS, SD, mesh or security feature is removed. Actual firmware matrix, host tests, emulator and final size gate must pass. Link-time optimization is experimental until device boot, display timing, radio, OTA, and hardware regression testing pass. Do not merge or promote if the gate fails.

No LAB publication request is changed on this candidate branch. The authoritative cumulative branch may finish its current release without cancellation. Candidate CI artifact is for validation only.


## CI 1232 correction
Build 1232 failed before measuring sizes: plain binutils reported that LTO objects needed a plugin, then FreeRTOS could not resolve app_main. Candidate B uses fat LTO objects, GCC-aware archive tools and explicit final LINKFLAGS. Existing 64 KiB gate remains mandatory. No partition or feature changes.
