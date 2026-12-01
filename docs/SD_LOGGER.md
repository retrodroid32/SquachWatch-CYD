# LAB R16.1.26 SD design

The logger has one bounded byte queue and one append implementation; card paths are recorded at enqueue, so a clock change cannot move earlier rows to another file. The daily schema adopts upstream `sd_row` (seven columns without GPS; GPS builds append latitude, longitude and accuracy, with blank stale fixes and FAKE for bench positions). Historical files are not rewritten. Existing per-target file schemas are unchanged.

The dedicated SPI and SDMMC worker drains buffered writes while retaining the prior 2.5 s/5 s media health checks. Browser access is still serialized by the I/O mutex and queued rows survive entering the browser. A successful file deletion removes only that file's pending rows; a busy initial listing is retried. A deferred independent worker can start after memory recovers. If the worker cannot be allocated or the display shares SPI, the single-loop fallback preserves bus safety and logging; it is not a latency guarantee. Unsupported/standalone board profiles are not converted into full SquachWatch ports by their mount adapters.

`sd_card_backend.cpp` contains the physical pin/bus/SDMMC policy. `sd_recovery.cpp` contains the retained volume and orphan-check logic. The legacy raw probe is limited to the classic dedicated SPI target; verbose diagnostic prints are opt-in via `-DSQW_SD_DETAILED_DIAG`. The canonical VFS repair remains available.

Serial `[sd]` counts committed batches' rows, dropped rows (including failed/ambiguous appends, queue overflow, pending records discarded on media changes) and offline rows. A failed close can leave durability uncertain; do not interpret a dropped count as proof a row is absent on the card.

Hardware validation: boot with/without card; hot insert/remove/reinsert; malformed/readonly/full card; concurrent browsing; midnight and first trusted clock; GPS fresh/stale/fake; SD contention under BLE/Wi-Fi load; heap and task stack high-water; duress wipe including multiple files; classic and S3 flash reserve.
