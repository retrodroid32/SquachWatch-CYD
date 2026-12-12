# Porting this fork's work onto upstream v1.51.1

Branch `integrate/upstream-v1.51.1-20261130` is upstream **v1.51.1** with this
fork's own work added on top. The old fork (master, the LAB branch
`lab/v151-r161-scanner-20261127`) is untouched until this has everything.

Source of the list: the 1,209 fork commits that are not byte-identical to an
upstream commit (`git cherry`), grouped by feature. Fork commits that were
themselves ports of upstream work (v1.50 signatures, December, the MORE INFO
card, the live terminal feed, fleet routers...) are already here by being
upstream, and are listed as such so nothing is lost by accident.

Status: **done** (ported and checked), **upstream** (already in v1.51.1),
**todo**.

## Infrastructure and security
| Item | Status |
|---|---|
| Fork OTA signing key, release site in one place (`site.h`), repo links | done |
| Mesh replay table 16 senders, legacy record still loads | done |
| OTA refuses unreadable version markers; one verdict for finish and console | done |
| Release workflow: LAB never signed, releases only from v* tags, inputs via env | done |
| Saved fleet-router AXON rows read back as UNKNOWN (#277) | done |
| Flasher ZONE before TIME, stale zone time, refusals reported | done |
| Five-board CI build, flash room report, merged images | done |
| Mesh: forget one peer's replay counter after a confirmed re-pair | done (both sides of the invite) |
| Mesh: messages in primary adverts, advert start verified/retried, outfit and nickname broadcast at once | upstream (merged from this fork) |
| Mesh invite: first ADD tap, DETECT/MESSAGES prerequisites explained, crypto-vs-phrase failure | done |
| NVS blob write failures handled (device policies) | done |
| Bluetooth updates kept on the CYDs | todo |
| Partition layout check against fork | done: smallest-slot gate (their port); the black box uses upstream's 128 KB at 0x3D0000 when free, otherwise the fork table's 48 KB at 0x3E4000 (same records, history kept). Upstream already refused to write where a partition sits. A USB reinstall with upstream's partitions.bin moves the box to 0x3D0000 and starts it empty |

## Upgrading a board from a fork build
| Item | Status |
|---|---|
| Type numbers: fork LISTENER 18 -> 20 in type filter, alert rules, lifetime counts, DEX, bingo, regulars, device policies; black box rows read through | done |
| Alert rules kept in the fork's own "alrules" layout | done |

## Boards
| Item | Status |
|---|---|
| 3.2" resistive CYD (`cyd32-st7798`) | done |
| Freenove 3.5": inversion off, QSPI DMA timeout restart, touch press fix, 40 MHz build | done |
| CYD32: Wi-Fi USE join policy (survey channel, direct join, retry) | todo |
| CYD32: lend the frame buffer during Wi-Fi scans/USE, flicker-free keyboard and lists | todo |
| CYD32: half-height (HALF8) buffered rendering with SD + GPS | todo |
| CYD 2.8: defer SD mount and SD worker when heap is low at boot | ported, CI/hardware pending |
| Band recovery rendering after a Wi-Fi check (4/8/16 bands) | todo |
| Freenove 3.5: native USB structured LOG service | todo |
| Freenove 3.5: SDMMC hot-plug, low-RAM deferral | ported, CI/hardware pending |
| Unbuffered fallback when the boot frame buffer cannot be allocated | todo (stashed, phase 2) |

## Alerts and targets
| Item | Status |
|---|---|
| ALERT RULES: alert / log only, min confidence, cooldown, wake | done |
| ALERT RULES: min repeats | done |
| Category lists from CLEAR's counter tiles | done |
| CLR on LOG asks first | done |
| Device policies: TRUSTED and ALWAYS ALERT per device | done |
| Timed snoozes with a SNOOZED DEVICES manager (UNSNOOZE per device) | done |
| WATCH button on ordinary alert cards | upstream (now toggles one device on the list) |
| WATCH roster: several targets, unread marker, long-press actions, return to roster | done |
| HUNT roster: several ranked targets, stable taps while RSSI reorders | done |
| Alert queue | upstream (alert pile) |
| Spam (tracker flood) | upstream; fork's DESK explanation todo |

## LOG
| Item | Status |
|---|---|
| DEVICES / EVENTS views (chronological events) | done |
| RSSI sparkline and trend on rows and alerts | done (rows use upstream's trail samples; alerts already had upstream's ladder) |
| Evidence kinds: exact SSID / name / payload evidence, MORE INFO evidence | done |
| Category list: green live / blue since-boot pill counts, name first | done: the fork's pill grid replaces upstream's counter tiles and CLASSIC counter lines (not on the 135-row screens, which keep upstream's) |
| BLACKBOX: show records hidden by CLR markers | upstream |

## HUNT
| Item | Status |
|---|---|
| Session history (display only) | done |
| Signal freshness fix (future lastSeen made live targets 0%) | done |
| Graph and footer layout, chart labels | done |
| Wi-Fi target: stay on its channel while the gauge is up | done |

## SD card
| Item | Status |
|---|---|
| UTC ISO-8601 timestamps when the clock is trusted | upstream |
| Health icon | done |
| File browser and viewer, two-confirm wipe-all | fork physical geometry, busy retry and exact queued deletion ported; CI/hardware pending |
| Hot-swap: presence monitor, automatic remount, RESCAN | retained classic CMD0/FAT context and SDMMC first/hot insertion ported; CI/hardware pending |
| Stop after failed or slow appends; batched writes | R16.1.26 daily queue/worker ported; enqueue-time filename, counted drops, exact file deletion, multi-batch wipe; CI/hardware pending |
| Additional fork SD evidence formats | todo |

## GPS and status
| Item | Status |
|---|---|
| CYD GNSS receiver | upstream (`CYD_GPS`); fork's UBX decoding (NAV-PVT/SAT/STATUS/POSLLH/TIMEUTC) done |
| GPS fix icon next to SD; Wi-Fi/SD/GPS icon toggles | Wi-Fi and SD icons and toggles done; GPS is upstream's own GPS label on CLEAR |
| Diagnostics: GNSS page, scroll and paging | upstream (GPS lines, paging on small screens); NMEA/UBX counts added |
| Status light: seven brightness levels | upstream |

## Detection
| Item | Status |
|---|---|
| v1.50 / v1.51 signatures, LISTENER, AirTag owner state, Find Hub | upstream |
| Remote ID: eight-aircraft tracker | done |
| Remote ID: packed BLE, Parrot beacon, NAN, Wi-Fi beacon, bare-UUID rejection | done (Wi-Fi beacon and bare-UUID rejection were upstream; NAN is recognised, not decoded) |
| Drone OUIs: FIMI, HOVERAir, Zipline, MA-M /28 prefixes | done (upstream's lower DJI/Parrot grades kept) |
| Flock: firmware prefix, wildcard-probe corroboration, exact serial SSID | done (serial SSID was upstream; upstream's removal of Espressif-shared prefixes kept) |
| Deauth: disassociation bursts | upstream |
| Raw BLE scan: active name requests, 64 results | done |
| Raw scans: ignored / WATCH / HUNT marks, return to results after actions | upstream |
| Channel yield for the Wi-Fi sweep | done |
| Larger Wi-Fi receive mailbox | done (16; 64 on S3) |

## Look and feel
| Item | Status |
|---|---|
| Privacy mode | upstream; fork's extra masked places todo |
| Measured name fitting (`ui_fit`) | module done; remaining screens todo |
| Pet throw streak (rolling minute), jail-ball, grab cancel fixes | upstream (its own STRIPES/jail version) |
| Speech bubbles clear of status icons | done (upstream moved Squachy's bubbles itself; the red message bubble fixed) |
| Time zone row arrows both ways | done (upstream still had the bug) |
| December, info card, terminal feed, costumes | upstream |
