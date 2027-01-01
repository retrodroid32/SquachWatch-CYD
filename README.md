# SquachWatch-CYD

> Surveillance-device detector for the ESP32-2432S028R ("Cheap Yellow Display") and a few other ESP32 boards.

**This is retrodroid32's fork** of
[skizzophrenic/SquachWatch-CYD](https://github.com/skizzophrenic/SquachWatch-CYD).
v1.26.0 "Opening Night" is built on upstream's master as of December 30,
2026 (its v1.56 release and the work after it, including
[Spectrum](#spectrum), [Serious Mode](#serious-mode), the new LoRa pages and
the DAILY RECAP), with this fork's own GPS, SD, mesh, display and flasher
work on top, for the boards listed under [Boards](#boards). Flash it from
**[this fork's web flasher](https://retrodroid32.github.io/SquachWatch-CYD/)**.
Test builds of what comes next are on the flasher's
[`?lab=1`](https://retrodroid32.github.io/SquachWatch-CYD/?lab=1) page.

SquachWatch-CYD sniffs WiFi and Bluetooth for known wireless signatures
of Flock Safety cameras, Axon body cameras, recording glasses, card
skimmers, AirTags, drones, proximity beacons and pentest hardware. On the
2.8" CYD it listens on 2.4 GHz and runs standalone on the bare board — no
PC, no extras, just plug it into USB. The T-Deck Plus hears more: it listens
to LoRa and has GPS for wardriving (see [Boards](#boards)).

The UI is a vaporwave-themed take on the **SquachWare** aesthetic: matrix
digital rain, Squachy the mascot, full-screen dramatic ALERT overlays, and
the glitchy SquachWatch wordmark.

<p align="center">
  <a href="https://retrodroid32.github.io/SquachWatch-CYD/emulator/" title="Drive it in your browser">
    <img src="docs/demo.gif" width="640"
         alt="SquachWatch booting, Squachy in the VOID EYE costume on the synthwave sunset, a Flock camera detection card, his reaction to it, and a visiting SquachWatch walking on to say hello">
  </a>
</p>

<p align="center">
  <b>That is the firmware itself, not a mockup.</b><br>
  Every frame above was rendered by the same C++ that runs on the board,
  compiled for a PC.<br>
  <a href="https://retrodroid32.github.io/SquachWatch-CYD/emulator/"><b>Click it to drive it in your browser &rarr;</b></a>
</p>

## Three modes: Squachy, the desk, or just the data

<p align="center">
  <img src="docs/modes.png" width="880"
       alt="The same board in its three modes: Squachy on the main screen, the desk clock, and TERMINAL MODE's dashboard of windows">
</p>

The **MODE** button, bottom right, steps through three ways of using the same
detector. Detection never changes between them; only the screen does.

- **Normal.** Squachy, the counters, the backgrounds and the pets. The fun one.
- **NEWSROOM.** The log as a late-night newscast, on the Freenove ESP32-S3
  boards and the T-Deck Plus (not the CYDs here: see [NEWSROOM](#newsroom)).
- **Desk.** A big clock with Squachy under it, a focus timer, and a small card
  when something turns up. Made to sit on a desk all day.
- **TERMINAL MODE.** No mascot, no animation: a desktop of windows built for
  people who want the tool. A **LOG** of every device you can sort by time,
  kind, device or signal (tap a heading, tap again to flip it), an **AIR**
  graph of how busy the airwaves are, **COUNTS** by kind, and the **LATEST**
  catch. Tap a line (or LATEST) for WATCH, HUNT, INFO or IGNORE. Alerts still
  take the full screen. It stays on through restarts until you change it.
  Left alone for 3 seconds it rests: 4 redraws a second, then 2 after 30
  seconds with the processor slowed down. Scanning carries on at full speed,
  and a touch, a key or a new catch wakes it at once. (Not on the Tab5 or
  the 7" CrowPanel.)

From the main screen MODE opens NEWSROOM (on the boards that have it), then
TERMINAL MODE, then the desk, then Squachy again. On the CYDs it goes straight
to TERMINAL MODE.

### Serious Mode

<p align="center">
  <img src="docs/serious.png" width="660"
       alt="SERIOUS MODE on a 320x240 screen: 4 DETECTED, then one row per kind (PLATE READERS, TRACKERS, SMART GLASSES, CAMERAS, MICS) with its signal, a Bluetooth traffic graph, and SCAN, LOG and MODE; in amber FIELD, NIGHT RED and the light DAYLIGHT colors; and the first-boot question HOW SHOULD IT LOOK?, Squachy with JOKES AND ALL beside SERIOUS with a big -58, JUST THE TOOL.">
</p>

For when you want the detector and nothing else. **Serious Mode** is the same
detection and the same alerts as a plain instrument: no Squachy, no pets, no
NEWSROOM, no jokes. The home screen is a count and a row per kind of device,
with its signal. **COLORS** picks FIELD (amber), NIGHT RED or DAYLIGHT.

A new board asks at first boot (**HOW SHOULD IT LOOK?**), and **SETTINGS >
SERIOUS MODE** switches it either way later. On the Freenove ESP32-S3 boards
and the T-Deck Plus. The classic CYDs in this fork have no flash to spare for it.

## What it detects

| Type | What | How |
|---|---|---|
| `FLOCK` | Flock Safety ALPR cameras | 49 WiFi OUI prefixes + `flock-` and bare `Flock` SSIDs + BLE names (Flock, Penguin, Pigvision, a bare ten-digit battery serial) + company ID `0x09C8` + Flock's own BLE service UUID + the two factory-default addresses of a not-yet-set-up Flock radio |
| `AXON` | Axon body cameras, TASERs, LE equipment, and other police body and in-car video (BodyWorn, VIEVU, PRO-VISION, Zepcam, Digital Barriers) | WiFi OUI + SSID prefixes `AB2-`/`AB3-`/`AB4-`/`AXON-` |
| `META` | Camera glasses — Ray-Ban Meta, Snap Spectacles | BLE service UUID `0xFD5F` + Meta / Luxottica / Snap company IDs + Snap's own WiFi OUI |
| `SKIMMER` | Bluetooth card skimmers (HC-05/06/03, RN42, BT04-A) | BLE advertised-name match + SPP UUID `0x1101` + 3 OUI |
| `RAVEN` | Raven gunshot detector | Any service UUID from `0x3100` to `0x3500` |
| `AIRTAG` | Apple AirTag / Find My trackers | Company ID `0x004C` + Find My payload check |
| `DRONE` | Remote ID drones, and police and military drones (Teal, Shield AI) | Teal and Shield AI WiFi OUI; Remote ID in a BLE advert's service data (`0xFFFA`) or in a WiFi beacon's vendor element, then the ASTM F3411 message **decoded** — aircraft position, altitude, serial, and the operator's location |
| `ALPR` | Plate readers and traffic cameras: Motorola Solutions, Genetec, Carmen, Redflex | WiFi OUI (Motorola, Genetec, Carmen ANPR, Redflex) |
| `CAMERA` | Generic / covert IP cameras, action and 360° cameras | WiFi OUI (Wyze, Amazon, Tuya, Verkada, Avigilon, Axis, Dahua, EZVIZ, Insta360, …) + Verkada's, GoPro's and Insta360's Bluetooth IDs and Axis's company ID |
| `SAMSUNG_TAG` | Samsung Galaxy SmartTag / SmartTag+ | BLE service UUID `0xFD5A` |
| `GOOGLE_TAG` | Google Find My Device trackers (Chipolo, Pebblebee, Moto Tag) | BLE service UUID `0xFEAA` |
| `TILE` | Tile BLE trackers | BLE service UUID `0xFEED` / `0xFEEC` |
| `RING` | Ring doorbells / cameras | 15 WiFi OUI (Ring LLC's registered block + Amazon's) |
| `DEAUTH` | WiFi deauthentication floods | Rate-detected burst, not a signature: 12 deauth or disassociation frames in 3 s from one transmitter, or 6 of them to the broadcast address, or 24 broadcast ones from any mix of senders (a tool spoofing many networks at once) |
| `EVILTWIN` | Rogue / spoofed access points | One SSID beaconing from two BSSIDs that disagree about encryption |
| `IBEACON` | Retail proximity beacons | Exact Apple header `4C 00 02 15` — **off by default**, see below |
| `MY ALERT` | WiFi networks whose names match your own patterns | Settings → MY ALERTS; see [Alert controls](#alert-controls) |
| `HACKER` | Flipper Zero, Pwnagotchi, WiFi Pineapple, ESP deauthers, wardrivers (WardriveESP, GhostESP, Piglet), a Biscuit | Flipper Zero's service UUIDs `0x3081`–`0x3083` and its name (not Flipper's company ID or OUI, which the BUSY Bar desk sign uses); the Pwnagotchi's own beacon payload; `Pineapple_` and `pwned` SSIDs; one radio using four or more network names in two minutes (karma; not on the 3.2" CYD) |
| `LISTENER` | Smart speakers with microphones (Sonos, HomePod; Echo and Google speakers only while being set up) | 15 Sonos WiFi OUI, Sonos company ID `0x05A7` and UUID `0xFE07`, a HomePod's "Hey Siri" block, the `GoogleHome` setup hotspot — **off by default**, see below. PLAUD AI voice recorders (company ID `0x0FB2` + their OUI) have a **RECORDER** switch of their own, **on by default** |
| `LORAWAN` | A LoRaWAN operator's network in range (a utility's meters, city sensors, The Things Network) | LoRa boards only, with LORA set to LORAWAN: the DevAddr prefix of a data frame, looked up in the LoRa Alliance NetID registry. One alert per operator, not per device |

### Confidence is per signature, not per type

Every hardware prefix in the firmware was checked against the IEEE registry
rather than against other detectors. Of 97 rows: **33 High, 4 Medium, 60
Low** at the time; today, with everything added since, it is 338 rows:
**180 High, 94 Medium, 64 Low**.

That grading matters most on `FLOCK`, where exactly **one** of 49 prefixes is
registered to Flock Safety and the rest are the generic chip and module
makers' blocks they build on (Espressif, Liteon, Silicon Labs and friends) —
real evidence, shared with every dev board on earth.
`ALERT FILTER` is a minimum-confidence gate, so setting it to High keeps a
passing ESP32 in the log without taking over the screen.

The audit also removed `00:0E:58`, which sat here for eleven releases
labelled "Vigilant" and is registered to **Sonos**. Every speaker in range
was being logged as a plate reader. It is back now as what it is: a Sonos,
under `LISTENER`.

`IBEACON` ships switched off — not a judgement about importance, one about
volume. One shop can put more beacons in range than this device would
otherwise see all week. It is one tap away in `TYPE FILTER`.

`LISTENER` ships switched off too: a speaker on your own kitchen counter is
not news. Turn it on for a hotel or rental check. Voice recorders are the
exception: RECORDER is its own row in `TYPE FILTER` and starts on, since
nobody leaves one running in a room by accident. It counts in the main
screen's CAM column, with the cameras, because that is the question the
column answers in a strange room: what in here is recording? Sonos is
certain as the maker and likely as a microphone (a few Sonos models have
none). A HomePod shows only when someone near it says "Hey Siri", and then
it is certain. An Echo or a Google speaker on the room's WiFi looks like any
other Amazon or Google device, so it shows only in setup mode.

## Boards

Not sure which to buy? The **2.8" CYD** (ESP32-2432S028R) is about $15 and
is the board everything here is designed on: built-in 320×240 TFT,
resistive touch, a microSD slot and an RGB light, and nothing else to add.

This fork builds and tests these boards, and every one is on
[its web flasher](https://retrodroid32.github.io/SquachWatch-CYD/):

| Board | Flasher choice | Worth knowing |
|---|---|---|
| 2.8" CYD — ESP32-2432S028R, ST7789 | CYD (ST7789) | The usual screen. The SD card mounts at boot; DIAGNOSTICS shows its state |
| 2.8" CYD — ESP32-2432S028R, ILI9341 | CYD (ILI9341) | The older batches. A solid white screen on one build means try the other |
| 3.2" CYD — ST7798 (E32R32P) | 3.2" ST7798 | Resistive touch, GPS on RX 35 for wardriving |
| Freenove ESP32-S3 2.8" — FNK0104 | Freenove S3 2.8" | Capacitive touch, SDMMC card slot, WS2812 light. Runs its screen at 40 MHz only, which fixes the garbled and torn picture. Optional **LoRa** with a wired-on Seeed Wio-SX1262: [docs/LORA-ADDON.md](docs/LORA-ADDON.md) |
| Freenove ESP32-S3 3.5" — FNK0104N | Freenove 3.5" | The black 3.5": 320×480 on its own QSPI driver, capacitive touch, SD. 40 MHz by default; an 80 MHz build is under the flasher's options for a smoother picture if your panel takes it. Optional **LoRa** with a wired-on Seeed Wio-SX1262 (experimental on this board): [docs/LORA-ADDON.md](docs/LORA-ADDON.md) |
| LilyGo T-Deck Plus | T-Deck Plus | Keyboard, trackball, GPS for **wardriving**, SD card, battery, and **LoRa** (Meshtastic and MeshCore). WiGLE files download from it in the flasher. LoRa details in [docs/LORA.md](docs/LORA.md#on-the-lilygo-t-deck-plus) |

Upstream supports many more boards (the ESP32-C5 boards, the T-Watch,
Cardputer, StickS3, Tab5 and others). This fork does not build or test
them; for those, use
[upstream SquachWatch](https://github.com/skizzophrenic/SquachWatch-CYD).
Their builds are still in `platformio.ini` if you want to try one yourself.

## Web Flash

No build tools, no IDE, no cloning anything — flash a board straight
from your browser:

**[https://retrodroid32.github.io/SquachWatch-CYD/](https://retrodroid32.github.io/SquachWatch-CYD/)**

Works in Chrome, Edge, or Brave on desktop. Pick your board from the list,
then click Connect & Install, done. **AFTER INSTALLING** has SET TIME & ZONE,
DOWNLOAD WIGLE FILE (T-Deck Plus and the 3.2" CYD), ADD ART PACKS (which
copies ALLEY CAT to the SD card and switches it on), and the console. Test
builds are on the same page with `?lab=1`. Leave the page open a moment afterwards: once the board
reaches its main screen, the page sets its clock and time zone.

## Build

Three steps:

1. Install [PlatformIO](https://platformio.org/) (CLI or VS Code extension).
2. Clone the repo:
   ```sh
   git clone https://github.com/retrodroid32/SquachWatch-CYD
   cd SquachWatch-CYD
   ```
3. Build and flash:
   ```sh
   pio run -t upload
   ```
   For a board that is not the default three, name its build, e.g.
   `pio run -e freenove-s3-40mhz -t upload`. The fork's boards are
   `cyd`, `cyd-ili9341`, `cyd32-st7798`, `freenove-s3-40mhz`,
   `freenove-s3-35`, `freenove-s3-35-40` and `tdeck-plus`.

The first build pulls the TFT_eSPI, XPT2046, and NimBLE-Arduino
libraries; after that it's incremental.

A full beginner-friendly walkthrough is in [docs/BUILD.md](docs/BUILD.md).

## Updating

Your settings, PIN and squad stay put whichever way you go.

| How | Where | Boards |
|---|---|---|
| **UPDATE OVER WIFI** | Settings → SYSTEM → UPDATE FIRMWARE | Every board. It joins a saved network (or lists the ones in range and takes the password) and downloads the release for its exact board from this fork's site |
| **UPDATE OVER BLUETOOTH (BETA)** | The same screen, then [the update page](https://retrodroid32.github.io/SquachWatch-CYD/update/) in a desktop browser | The Freenove S3 boards and the T-Deck Plus. The CYDs dropped it to make room |
| **USB** | The [web flasher](https://retrodroid32.github.io/SquachWatch-CYD/) | Every board, and the way back if the other two can't get through. **USB LINK** on UPDATE FIRMWARE shows a QR code for this fork's flasher |
| **UPDATE SQUAD** | The same screen | Tells your squad to update themselves; see [Updating the squad](#updating-the-squad) |

Every over-the-air update is signed, and a board refuses anything not signed
by this project or not built for its own board. A new version starts on trial: if
it crashes or loses power in its first 30 seconds the board goes back to
the one it had, and **SWITCH TO** on the same screen goes back by hand.
While it downloads, the screen turns into a broadcast: "UPDATE IN PROGRESS.
DON'T TOUCH THAT DIAL." (on boards with PSRAM, and on every classic board,
whose updater draws it; the others keep the plain progress bar).

### The classic CYDs are on the updater layout

Upstream v1.54.0 moved its classic ESP32 boards to an updater layout: a small
updater plus one 2.75 MB slot for SquachWatch. This fork's classic CYDs (2.8"
ST7789, 2.8" ILI9341 and 3.2") follow from v1.24.1, since v1.25.0 no longer
fits half of the old two-copy layout. On the new layout they get NEWSROOM and
its Theater and [Serious Mode](#serious-mode) too; the
six newer outfits and the four newer backgrounds stay on the S3 boards and
the T-Deck.

- **New installs** from the web flasher go straight onto the new layout.
- **A board on v1.24.0 or older** updates over WiFi to **v1.24.1**, the
  stepping stone, which offers **MOVE + UPDATE**: it moves itself onto the
  new layout over WiFi in about a minute and keeps its settings and logs.
  For a tenth of a second it rewrites its storage map, and the screen says
  so: don't unplug it then. If power is lost at that moment, it needs one
  USB install from the flasher. Or install v1.26.0 over USB straight away.
- After the move, **SWITCH TO** (going back to the previous version) is
  gone; WiFi updates come through the updater.

The 3.2" CYD is the fullest, and leaves out the karma check, the boot clock
join (its GPS sets the time), and a few of Squachy's boot, 3 AM and hang-out
lines.

When a WiFi update can't get through, the screen says which thing is in the
way: a hotel or school network that wants a sign-in page first, a network
that blocks the site, a router that can't look the name up (the board then
tries the site's fixed addresses), or the site being slow, down or
secure-only. Each message ends in a short code in brackets to quote if you
ask for help. Those messages arrived in v1.33.0, so a board on anything
older that can't reach the site needs one USB install to get them.

### Knowing there is an update

Two ways, neither of which installs anything. At boot, a board with a saved
WiFi network joins it for about a second, asks this fork's site for the latest
version of its own build, and lets go again, all before Bluetooth starts;
**UPDATE CHECK** on the SYSTEM page turns that off. And every board's hello
to its squad carries its version, so a board that hears a member running
something newer knows without touching WiFi. Either way a **System
Properties** window opens over the main screen after the intro, and waits
for you. Its **Update** tab says what you are running, what is out and where
it was heard; **Notes** has the release's own lines when the site sent them;
**Board** has the build, both firmware slots, uptime and memory. **Update
now** downloads and installs it, **Later** (or a tap outside) closes it, and
the **Look for updates every boot** box is the same switch as UPDATE CHECK.
Until you install it, the SYSTEM row reads UPDATE and UPDATE FIRMWARE names
the version.

**WIFI NETWORKS** on the SYSTEM page is where the board keeps the networks it
knows: up to six, with USE marking the one it tries first. ADD picks one from
a scan and takes the password on the board's keyboard; it is not checked by
joining, since joining means giving Bluetooth up until a restart, but at the
next boot check, and each row then says how that went: joined, wrong
password, or not found. At boot the board scans, joins the USE network if it
is there and otherwise the strongest saved one that is, so home and work both
just work. The update flow does the same, and only shows its own list when
none of the saved networks is in range. REMOVE takes one off the list.

## Usage

1. Plug the CYD into USB-C.
2. **Cold Open** plays: a pirate broadcast on CH 1337, Squachy talking to
   camera, the SQUACHWATCH banner with the build's own version (from
   `git describe`, so a working-tree build says so), then straight to the
   main screen. About 6.5 seconds on power-on and on the first boot of a
   new version, 3.6 when the board restarts itself; a tap skips it. After
   a crash the old splash comes back with the crash card instead.
3. The main screen appears: your chosen background, Squachy, and a counter
   button along the top for each kind of thing in range. He says something
   reassuring every thirty seconds.
4. The three soft buttons at the bottom:
   - **`[ SCAN ]`** — swaps the bar for **`[ BLE ]`** **`[ WIFI ]`**
     **`[ BACK ]`**. BLE lists the Bluetooth devices in range, WIFI the
     networks, each with its signal: a green-screen SCAN.LOG while it
     listens, then RESULTS.LOG. Hold a result to open its alert card.
     The WiFi sweep only listens; it sends nothing.
   - **`[ LOG ]`** — open the detection log, each device once. It survives
     a restart: about 1,800 sightings are kept in flash.
   - **`[ MODE ]`** — the next mode: the desk clock, then TERMINAL MODE,
     then back to Squachy (see [Three modes](#three-modes-squachy-the-desk-or-just-the-data)).
   - On the LOG screen the third button is **`[ CLR ]`** — wipe the log and return.

   A tap near the left or right edge of the main screen changes the
   background (right edge forward, left edge back), unless **LOCK
   BACKGROUND** is on. Squachy likes a tap or a stroke (that's petting him);
   a fast swipe across him sends him sliding into the wall; press and hold
   to pick him up.
5. When something is detected, the device **flashes a full-screen ALERT**:
   a header strip in the detection's own colour with the type in the
   Bangers face, a data plate with the vendor, the device's own name where
   it broadcasts one, its MAC and a signal meter, and a gauge showing what
   was found with the instrument grid over it. Tap anywhere to dismiss
   early, or it clears itself after 10 seconds. A device on your watch list
   gets LOCKED ON instead, which waits for your tap (see
   [Alert controls](#alert-controls)).

If a microSD card is present, every detection is also appended to
`squachwatch-YYYYMMDD.log`, one file per day (`squachwatch-nodate.log` until
the clock is set). A device that went quiet and comes back gets a row of its
own too, so a day's file has everything the screen showed that day. Each row is CSV: `time,type,rssi,mac,channel,vendor,name`,
where the time is UTC once the clock is set and milliseconds since boot
before that. Boards with GPS add `lat,lon,accuracy` columns, filled in
while they have a fresh fix.

**Settings** sorts its rows into cards, one per group, each with a
coloured strip that names it and sums it up ("2 OF 5 ON"). Tap a strip to
fold the card away; it stays folded. A row you have changed from its
default wears a dot, and its card's strip grows a **RESET** chip that puts
just that group back. **RESTORE DEFAULTS** on the SYSTEM page puts every
setting back, keeping your squad, WiFi networks, MY ALERTS, log and
unlocks. Removing a saved network, a MY ALERT or an ignored device happens
at once, with a six-second **UNDO** strip in case your thumb slipped.

### The clock

Most boards have no GPS. The ones that do (the T-Watch S3 Plus, the T-Deck
Plus, the Marauder V8, the Cardputer ADV with a Grove GPS, and the GPS
builds for the 2.8" CYD and the Freenove S3) set their clock from it when
they have a fix. The board never joins a network to scan. But it
does join one for the update check at boot, and for UPDATE OVER WIFI, and the
clock rides along (with UPDATE CHECK off, the 2.8" CYDs and the Freenoves
still join your saved network once at boot when a power cut lost the time,
for the time alone, then restart once; the SD log's dated files need it): one NTP round trip while the radio is up anyway, about a
second. The zone is yours to pick, and there are three ways: the web
flasher sends this computer's clock and zone down the same cable after
every install (and its **Set Time & Zone** button does it again any time); the first time the clock is set
with no zone chosen, a card on the main screen asks, with the live time in
the zone it shows so you can see when it's right; and the **ZONE** row on the
DESK SETTINGS page changes it later (tap its left half to step west, its right
half to step east). Daylight saving takes care of itself. Without
a saved network the clock can still be set over serial with a `TIME <epoch>`
line, and `ZONE US EASTERN` sets the zone the same way. The console runs at
2,000,000 baud on the classic CYDs; your board's speed is the `monitor_speed`
in `platformio.ini`.
And every squad hello carries the sender's clock and zone, so a board with
neither takes them from the first member it hears: update one board by USB
and the rest of the squad know the time within a minute of meeting it.
Until the clock is set, timestamps count from boot. The board keeps a
note of the time in flash every ten minutes, and a cold boot with no clock
starts from that note: not the right time, since nobody knows how long the
power was off, but never earlier than the note, which keeps the day count
honest. Such a clock is used for the date only; the LOG times, the night
tag, the hour lines and the desk digits wait for a real answer. After seven
cold boots in a row on a guess, the December look stops trusting it too.

Once it is set, the LOG shows the real time of each catch (or the date, for
one from another day); the alert card says **AT NIGHT** for anything caught
between eleven and five, and Squachy's line sharpens to match; he says hello
once a day with the date in it, knows whether it's Monday, lunch, the three
o'clock slump or two in the morning, and counts the days since the board
first knew the date: a week, a month, a hundred days, a year.

**BANTER** on the APPEARANCE page sets how much he talks when nothing is
happening: IMPORTANT (idle chatter off; he still speaks for a catch, a
message, a newer release and the daily hello), LESS, NORMAL or MORE. The
set pieces two Squachys act out follow the same setting.

### Desk mode

<p align="center">
  <img src="docs/desk-mode.gif" width="640"
       alt="Desk mode: the date and time in big digits over the fire scene with Squachy talking below; a catch appears as a small card; a squad message drops out from behind the clock with the sender's polaroid; the focus timer starts; the LOG shows real times; the time zone card asks once.">
</p>

**MODE** on the main screen turns the board
into the thing beside the keyboard: your background, the date and the time in big seven-segment
digits on a plate over it, Squachy underneath doing what he does, and a
focus timer. **FOCUS 25** starts twenty-five minutes: the scene clears, he
goes still and quiet, and when it runs out the light on the back goes
green, he tells you to stand up, and a five-minute break counts down on its
own. A tap on the running timer stops it. The desk keeps its own
background, picked with a tap at the left or right edge and remembered
separately from the main screen's; a tap at either end of the clock's plate
changes what plays inside it. Detection keeps running behind all of
it: by default a catch shows as a small card by the buttons instead of the
full ALERT (tap it for the full card; DESK ALERT below changes that), and a
squad message stands where Squachy
stands, as a polaroid of the sender's Squachy with his name in the margin,
the message on a note beside it and the time it came, until you tap it.
The power saver never dims this screen.

**Settings → DESK SETTINGS** is the desk's own page (the gear on the desk
opens it too):

| Row | What it does |
|---|---|
| **OPEN DESK** | Goes to the desk |
| **BACKGROUND** | The desk's scene, separate from the main screen's |
| **CLOCK FONT** | DIGITAL (seven-segment) or BANGERS |
| **CLOCK SIZE** | SMALL, MEDIUM, LARGE or X-LARGE. A size that would not fit across the screen is held back, so on narrow or upright screens X-LARGE may look no bigger than LARGE |
| **CLOCK BG** | What plays inside the clock: PLAIN, RAIN, SNOW, TOASTERS, FIRE, STARFIELD or FIREFLIES |
| **CLOCK FORMAT** | 12 HOUR or 24 HOUR |
| **DESK ALERT** | What a catch does on the desk: CARD (the small card, the default), BIG CARD (a box over most of the screen for a few seconds) or FULL SCREEN (straight to the full ALERT). A tap on either card opens the full alert |
| **ZONE** | Your time zone |
| **SQUAD ON DESK** | Whether visiting squad members turn up under the clock at all. OFF by default |
| **HOW MANY** | How many of them, the same choices as the SquachMesh menu's CROWD. Follows CROWD until you change it |
| **VISITOR** | With one visitor: CHATS (the two of them talk in place, bigger, with their words up on the clock) or FULL VISIT (the main screen's whole visit: walk in, high five, set pieces, emotes) |

### NEWSROOM

<p align="center">
  <img src="docs/newsroom.gif" width="640"
       alt="NEWSROOM on a 2.8 inch CYD: the TONIGHT headlines and the HTP NEWS logo over a turning globe; Squachy at the anchor desk with a COMING UP list; BREAKING NEWS in big block letters on a red band, then a DRONE alert card with TAP FOR MORE INFO; the anchor reading an OWASP release off the wire; movie night from the back row, five heads in the dark heckling the screen; and a rainbow shooting star with The More You Know written along its trail.">
</p>

**MODE** on the main screen turns the board into a late-night news channel
about the room it's in. Detection is exactly the same as on every other
screen; the show is the log told better. It stays on through restarts until
MODE moves you on to TERMINAL MODE.

<p align="center">
  <img src="docs/sw.gif" width="640"
       alt="[sw] squachwatch on a 2.8 inch CYD: white words on black; the late-night call-in set with a caller in signal bars and then Kittens on line 2; the [sw] KITCHEN going up in flames until colour bars and TECHNICAL DIFFICULTIES; an ad for this ad zooming into itself; then WE INTERRUPT THIS PROGRAM and Kittens up close, yelling about a file called PASSWORDS.">
</p>

- **The desk.** Squachy or one of ten other anchors (each with a shift: the
  Elder on mornings, Dale or Nightdesk late, Captain Signal on weekends)
  reads the night's stories. Each catch walks on as a guest on the monitor
  over the anchor's shoulder, played by Squachy in a costume for its kind.
  **TAP FOR MORE INFO** opens its real alert card, and BACK returns to the
  show where it left off.
- **Between stories.** Field reports, case files, BY THE NUMBERS, the signal
  weather (WiFi by channel), the staff's own segments (Signal Traffic, The
  Markets, In Memoriam, Corrections, Cold Case and more), commercials for
  the outfits and pets, viewer mail from your squad, bloopers, and the band
  playing out. The lines come off a deck, so nobody repeats until the rest
  have been said.
- **Squad mail.** A message from your squad shows in the bottom bar as
  **SQUAD MAIL**. Tap the bar (or **MAIL** on the remote) for the message and
  three ready answers that fit it, or **TYPE...** your own on the keyboard. Opening it is what
  sends the read receipt.

<p align="center">
  <img src="docs/squad-mail.png" width="480"
       alt="NEWSROOM with Lefty at the desk and a COMING UP list; along the bottom, SQUAD MAIL with the start of a message, FLOCK CAM, beside IN RANGE 7 and MODE.">
</p>

- **BREAKING NEWS.** A serious catch cuts in, but only the first time the
  show sees that device, and again if a tracker starts following you.
  Repeats stay in the log and the stories. Its WHAT TO DO card has steps for
  that kind of device, and a
  **YAH, I KNOW** button in the ticker: a tap snoozes that device for an
  hour, the same as SNOOZE on the alert card. Three or more at once share
  one ROUNDUP.
- **Movie night.** Every third episode: a feature picked from what the board
  heard tonight, a 1950s safety short, trailers and serials, heckled from
  the back row. **SWT3K** on the remote stays at the movies. Only a tracker
  that has followed you through two stops interrupts, and the movie picks up
  after.
- **SquachWatch Theater.** Boards with a microSD slot play real films and
  games from the card: unzip a movie pack onto it (the flasher's MOVIE PACK
  button, or the zips on the
  [v1.55.2 release page](https://github.com/skizzophrenic/SquachWatch-CYD/releases/tag/v1.55.2))
  and the remote grows **MOVIES** and **GAMES**. Five films with the back row
  talking through every one (A Trip to the Moon, A Is for Atom,
  Design for Dreaming, Destination Earth, and Tears of Steel,
  (CC) Blender Foundation, mango.blender.org), five
  pick-what-happens games (HACK THE PLANET, SQUACHY ON THE MOON, MARS NEEDS
  A SASQUATCH, BLURRY, and THE THING IN THE PINES, a campfire horror with
  nine endings and things to find), and bumpers between the shows. NOW
  SHOWING lists what the card holds; a game puts its choices in big buttons
  under the picture, and **TV** on the strip opens the remote if you want
  out. The regular pack is
  for the classic ESP32 boards, the HD pack for the S3 boards and the Tab5;
  the flasher offers the one your board plays. Films keep playing with the
  detector running, and a catch still gets its ticker line. On the S3 boards
  with a speaker a film can carry a soundtrack (a `.wav` beside it; Tears of
  Steel in the HD pack has one); **SOUND** on the remote turns it on and off.
- **It remembers.** Episodes count up, devices seen on three days join THE
  CAST OF HTP, mornings, Fridays and holidays look different, Sundays get THIS
  WEEK ON HTP, and from 3 to 6 AM the channel turns into **[sw] squachwatch**
  (below).
- **[sw] squachwatch.** White lowercase words on black, a call-in hour on a
  late-night set where the guest only answers in signal bars until Kittens
  takes line 2, a cooking hour with M3@TY that burns the kitchen down to
  TECHNICAL DIFFICULTIES, infomercials for nothing (one is an ad for this
  ad, punching into itself), a loop the back row notices, and a late movie
  once an hour. With no clock set it takes over for twenty minutes about
  every two hours anyway ("it is 3 am somewhere"). NEXT sends it back to the
  news; the faint **[sw]** in the remote's bottom-left corner turns it on or
  off any time.
- **WE INTERRUPT THIS PROGRAM.** About once an hour the signal gets hijacked
  between segments: static, the WE INTERRUPT card, and one of the cast up
  close on spinning wireframe, stuttering through a line (the Void, M3@TY,
  T0@$TY, Kittens, or on boards with the boot intro, the painted Squachy).
  Never during movie night, BREAKING NEWS or [sw]. A tap sends it away.
- **Real headlines.** With **NEWS FEED** on (Settings → SYSTEM, off from new)
  the ticker runs real security headlines and the anchor reads one on THE
  WIRE. See [Knowing there is an update](#knowing-there-is-an-update) for
  what it fetches and when.

**Working it:**

| Do this | What happens |
|---|---|
| Tap an empty spot | The remote: **NEXT** skips, **SWT3K** goes to the show's own movie night, **MOVIES** and **GAMES** list the card (NOW SHOWING), **SHOWS** sets each segment on, favourite or off. Along the bottom: **SOUND** (speaker boards), a **SLEEP** timer, **SPEED** (1/2X to 2X) and **TEXT**. It closes itself after 15 seconds |
| **MODE** and the **☰** key on the remote | MODE steps to TERMINAL MODE (then the desk, then Squachy); ☰ opens Settings, and BACK returns to the show |
| Tap the faint **[sw]** in the remote's bottom-left corner | [sw] squachwatch now, or back to the news if it's on |
| Tap during WE INTERRUPT | Back to the show straight away |
| Tap **IN RANGE** on the strip | Opens the LOG; BACK comes back to the show |
| Tap **CALL** on the desk | The anchor takes your call with true facts about the room |
| Tap **TAP FOR MORE INFO** | The catch's real alert card |
| Hold anywhere for 1.5 s | Leaves the show for the main screen |
| **MODE** chip | On to TERMINAL MODE (then the desk, then Squachy) |
| T-Deck trackball | Press for the remote, roll right to skip; with the remote up the ball moves between its keys. Holding it 2 s is still POCKET MODE |

The serial console's `NEWSROOM` command opens it from any home screen. It

### Human sensing

<p align="center">
  <img src="docs/breathe-the-pressure.gif" width="640"
       alt="HUMAN SENSING: the SPECTRUM waterfall, the NOW, FLOOR, PEAK and MARGIN tiles and the MOTION graph on a still room, then someone walking through, then someone sitting still; the same screen on the watch and the Cardputer; and a router turning the board away, with the board waiting before it tries again.">
</p>

**SETTINGS > HUMAN SENSING** turns the board's WiFi radio into a motion
sensor. It joins your saved network (add one in **SETTINGS > WIFI
NETWORKS** first), pings the router fifty times a second, and watches how
the radio signal between them changes. A person moving through that path
changes it a lot; an empty room barely at all. It takes about 15 seconds
to learn the empty room, so keep still while it says PLEASE STAND BY.
Detection is off while it is open, and it says so before it opens.

The screen shows **SPECTRUM** (how fast the signal is changing, the newest
on top and the last 11 seconds sliding down), the **NOW / FLOOR / PEAK /
MARGIN** tiles, **MOTION** (the last 30 seconds against the line that
counts as movement) and a banner: CLEAR, PRESENCE (someone moved in the
last 15 seconds), or what the radio is doing. **RECAL** re-learns the empty
room, **SLEEP** turns the screen off while sensing carries on (a tap or a
key wakes it), and **BACK** goes to Settings. Detection pauses while this
screen is up: there is one radio. On the T-Deck, Backspace, R and S do the
same, and O hands the radio straight back to the detector; on the StickS3
and the Cardputer, the cursor's press re-calibrates and HOME leaves.

**Three more pages** on the boards with the room for them (the Freenove S3
3.5in and 2.8in, the T-Deck Plus and the Tab5): swipe, or press , and . on
the T-Deck, to turn the page. The dots at the top say which page you are on,
and the board comes back to the same page after a restart. These three are
**EXPERIMENTAL** and say so at the top of the screen: telling more than "something
moved" from one router's signal is hard, and they can be wrong. SENSING itself
is not.

| Page | What it shows |
|---|---|
| **SCOPE** | A radar of the WiFi paths around the board (your router plus the busiest other transmitters), each one lighting up as something moves through it |
| **SNEAK** | A game: START RUN, then cross the room without tripping the sensor. LEVEL sets how still you have to be (the Tab5 also keeps a high score table) |
| **VITALS** | Sit still between the board and the router and it reads your breathing from the signal: breaths a minute, a waterfall of the rhythm, a breath loop and a session log. NEW SESSION starts the log again. It is a toy, not a medical device |

<p align="center">
  <img src="docs/every-breath.gif" width="640"
       alt="The Tab5's four HUMAN SENSING pages (SENSING, SCOPE, SNEAK, VITALS), then VITALS on the Freenove S3 3.5 inch and SCOPE on the T-Deck Plus.">
</p>

It works best with you somewhere between the board and the router. If the
router refuses the board, it waits longer each time before trying again
(20 seconds, then 40, up to 5 minutes) instead of getting itself blocked.
A board switched off on this screen comes back to it. Privacy Mode keeps
the network's name and address off the screen and the console. Every
ESP32 and ESP32-S3 board has it, and so does the Tab5, which senses with
its own ESP32-C6 radio (it joins your network over the C6, so add one in
**SETTINGS > WIFI NETWORKS** first). The ESP32-C5 boards do not yet.

### Spectrum

<p align="center">
  <img src="docs/spectrum.gif" width="640"
       alt="SPECTRUM on a 320x240 screen, its four looks in turn: SIGNAL CITY, a skyline of the 2.4 GHz band with channel 11 tallest and a river of the last while under it; SCANNER, a WiFi hotspot on channel 1, 97% sure; BUG SWEEP finding a non-stop 2432 MHz sender, its level held at 32 dB; and SURF REPORT, the band as waves with Squachy surfing the biggest.">
</p>

**SETTINGS > SPECTRUM** shows the whole 2.4 GHz band live: not just the WiFi
and Bluetooth the detector can read, but anything using it, a microwave oven
and an analog video camera included. The board restarts into the screen and
restarts again when you press **BACK**. **Detection is off while it is open, so
there are no alerts**: there is one radio. It asks before it opens, and says so
at the top.

**MODE** turns the page:

| Page | What it shows |
|---|---|
| **SIGNAL CITY** | A skyline, one building per slice of the band, taller where it is busier. The river underneath is the last while: tap it to go back in time |
| **SCANNER** | Tap a signal and it says what it probably is and how sure it is. **NAME** gives it a name the board remembers |
| **BUG SWEEP** | A plain signal meter for walking a room: how strong, which way it is going, and what is not usually here. **LEARN THIS PLACE** teaches it what is normal, **LOG** notes the level at a door, a clock, a vent |
| **SURF REPORT** | The band as waves coming in, and Squachy surfing the biggest one |

**LOOK** changes the colors, **-** and **+** zoom, and a tap puts a marker on
one frequency.

**What BUG SWEEP cannot do:** a WiFi camera looks like any other WiFi, and one
that records to a card says nothing at all. CLEAR means no jammer and no
non-stop video sender on 2.4 GHz. It does not mean the room is clean.

In this fork it is on the Freenove ESP32-S3 2.8" and 3.5" and the T-Deck
Plus. The classic CYDs keep the old two-slot layout, so not there.

It only listens, and only on WiFi channels 1 to 13. Upstream has it on the ESP32 and
ESP32-S3 boards with a touch screen, except the 3.5" and 4" CYDs, the CrowPanel 7
and the Wio Tracker L2 Pro; an ESP32 board needs the new flash layout. The Tab5
has it too: the first time you open it there, it offers a one-minute update for
the Tab5's radio. It is new: the names it gives signals are guesses.

## WATCH TARGETS, HUNT TARGETS and the fork's extras

<p align="center">
  <img src="docs/targets.png" width="660"
       alt="WATCH TARGETS on a 320x240 screen: MY KEYS at -52 dBm with a green up arrow and an amber !, NEIGHBOR'S CAM at -60 steady, BACKPACK at -66 with a red down arrow, THAT DRONE waiting for signal, and BACK, OPEN and LIST; beside it HUNT TARGETS, the same four with MY KEYS marked ON THE GAUGE, and BACK, HUNT and REMOVE.">
</p>

- **WATCH TARGETS** (tap the WATCH pill). Every device on the watch list, the
  strongest live signal first, with a closer, away or steady arrow and how
  long since it was heard. A **!** marks a card that went by without a tap.
  Pick a row and **OPEN** shows its card; **SHARE** sends it to your squad;
  with no row picked the third button is **LIST**, upstream's WATCH LIST page
  (names, when to alert, two weeks of days).
- **HUNT TARGETS** (tap the HUNT pill, or the HUNT row in Settings). Up to
  eight devices to hunt, ranked the same way, kept across restarts. **HUNT**
  puts the picked one on the gauge; **REMOVE** takes it off.

**Settings > FORK EXTRAS:**

<p align="center">
  <img src="docs/daily-recap.png" width="320"
       alt="DAILY RECAP for December 16: 13 devices today, NOTHING followed you, a bar for each hour of the day, and cards for a body camera, Flock, AirTag and a hacker tool, with Squachy in a Santa hat saying We had police company today">
</p>

| Row | What it does |
|---|---|
| IT'S FOLLOWING YOU | A card, and a sound, the moment a device has been with you at three of your stops over a quarter hour and at every stop in between. Once per device per power-on. On by default. |
| HOME QUIET | A device first met at home (a place where one of your saved WiFi networks is in earshot) stays quiet while you are home. Met anywhere else, or turning up somewhere else, it alerts as usual. Police gear and ALWAYS ALERT devices always alert. Off by default. |
| DAILY RECAP | Upstream's DAILY RECAP since v1.26.0 (the same setting as in Settings): a card at the hour you pick (6, 7, 8, 9 or 10 PM) with the last 24 hours by kind, the day hour by hour, and what followed you. Tap a kind for its LOG list. Needs the clock set. **SHOW RECAP NOW** opens it any time, and so does DIARY's TODAY. |
| CLOSER BUZZ | A sound and a toast when a watched device's arrow turns to closer, at most every 2 minutes per device. |
| BACKGROUND SHUFFLE | A different background every hour, or at every boot. |
| SQUAD MAP | Pins from your squad: spots they shared, and where they saw a device you shared (red). **SHARE SPOT** sends yours, on boards with GPS. |
| EXPORT MAP TO SD | Every sighting with a place, and the squad's pins, to `squachwatch-sightings.kml` at the top of the card, for Google Earth or Google My Maps. Places get positions on boards with GPS. A wipe (the duress PIN, FORGET EVERYTHING) deletes it with the log. |
| PLAY SNAKE | Also behind every cabinet on the ARCADE background when there's no movie pack on the card. |

**LoRa, this fork's additions** (the T-Deck, and the Freenoves with the
LoRa add-on):

<p align="center">
  <img src="docs/lora-scroll.gif" width="320"
       alt="LORA CHATS on the Meshtastic tab, newest message at the top, scrolling back through older messages with a yellow 10 NEWER and then 45 NEWER tag in the corner, and back up to the newest">
</p>
<p align="center">
  <img src="docs/lora-fork.png" width="660"
       alt="Three LoRa screens: MeshCore chats with the newest message at the top; LORA SETTINGS REGION with AUTO, EUROPE, AMERICAS, AUSTRALIA, TAIWAN and JAPAN 921-923 MHz; and SENDING with POWER, HOPS, names and PATH HASH 1 BYTE, MESHCORE: THE USUAL">
</p>

- **LORA CHATS** show the newest message at the top and scroll back through
  every message the board keeps (up to 256). After an alert the chat comes
  back where you were.
- **LORA SETTINGS > REGION > JAPAN**: the 920.5-923.5 MHz band with
  Meshtastic's JP LongFast, picked on AUTO by the Japan time zone, sending
  held to 13 dBm.
- **LORA SETTINGS > PATH HASH** (under SENDING): 1, 2 or 3 bytes for the
  MeshCore path hash on floods this board starts. 1 is what most repeaters
  expect; the bigger ones need newer repeater firmware.

Squad shares ride on squad messages (`WATCH!`, `SEEN!`, `AT!`), so they need
no new radio format; a board without this fork's code shows them as plain
messages.

## The alert card

A catch takes the screen as a card with a verdict on it: **NEW**, **MET
BEFORE** (a regular, with its name), **FOLLOWING**, or **SPAM FLOOD**, beside
the type and its icon. Under that is the trail: a line of the places you have
stopped at since the device was first heard, with the time at each, the
distance between them where the board has a position, and a YOU pin
standing on HERE. A row of ticks says why the verdict is what it is (AWAY from its
owner, at EVERY STOP, how many MIN it has been with you, CLOSER), a ladder
shows the last minute of its signal, and the rows under it give the rest:
who, the address, first and last seen, and for a tracker an OWNER row (WITH
OWNER, AWAY and for how long, or NOT SET UP for a tag nobody has paired),
then confidence. Every skin keeps the OWNER row; on a card short of room,
confidence goes first. Catches that arrive while a card
is up wait behind it and the **+N MORE** chip steps through them; before
this they were dropped. Only the first card gathers a line: in a crowd,
catches heard while a waiting card is up go to the LOG, and after a busy run
the main screen gets 15 seconds before the next card, with a **BUSY HERE**
toast counting what went to the LOG instead. A device you WATCH always
gets through.

**FOLLOWING** means the device was heard at three or more of your stops
over at least a quarter of an hour, and at every stop in between. A "stop"
is where the WiFi around you changes wholesale (or, on a board with a GPS
fix, 300 m from the last one), so it works without GPS; with GPS the stops
are spaced to scale and the legs carry distances. A tracker's card also says
whether it is **WITH OWNER** or **AWAY** from its owner, read from the
tag's own advert, with how long. A phone changes its Bluetooth address every
quarter hour and never earns FOLLOWING; a tag away from its owner keeps its
address for most of a day, which is exactly what makes the check work.

Five buttons along the bottom: **RING** (or **HUNT** where RING does not
apply), **WATCH**, **SNOOZE**, **IGNORE**, **INFO**. On the keyboards they
are their first letters, and **N** steps to the next waiting catch.

**INFO** opens the MORE INFO card, in the type's colour: a plain-English
headline, a **SURE**, **LIKELY** or **MAYBE** pill and WHY it says that,
the description (MORE pages through it), a TIP, and tiles for how often and
where you have seen it. On the T-Deck, the 3.5" and a sideways 2.8" it opens
inside your alert card skin.

**Hold a LOG row** and that device's card opens, the same card a catch
brings up, so its trail, owner state and signal are a press away. A card
opened this way stays until you close it, goes back to LOG, and is not
counted as a new catch; a tracker's card puts **HUNT** where SNOOZE was,
next to RING, and its INFO page starts with where it was seen when the board
had a position.

### Alert card skins

**Settings > APPEARANCE > ALERT CARD** puts the card in a window from
another operating system. Same card, same buttons, eleven looks:

| Skin | What it is |
|---|---|
| **TRAIL** | The card above, as it has always been drawn |
| **SUNSET 95** | Windows 95 bones in sunset colours: the verdict in the title bar, the chips in a menu bar |
| **NEON DESKTOP** | The card split into TRAIL, SIGNAL and DETAILS windows, the buttons a taskbar |
| **SYSTEM 7** | A classic Mac at dusk: menu bar, pinstriped title, RING as the default button. Opens with zoom rectangles |
| **GLASS** | Frosted glass over the sunset. Grows out of the middle, then a band of light sweeps across |
| **TILING** | A tiling window manager: tiles, a status bar with the queue as workspaces, hotkeys on the dock |
| **BEOS** | The yellow tab and a Deskbar. The tab slides in and the window unrolls under it |
| **AMIGA** | Workbench blue and orange. The alert is its own screen and rises over the Workbench |
| **NEXTSTEP** | Black title bar, grey bevels, a Dock with a tile for each catch |
| **XP LUNA** | Luna blue and a green RING. Dissolves in; a balloon pops up for a new catch |
| **AQUA** | Traffic lights, pinstripes and gel buttons, RING throbbing. Drops in like a sheet |
| **TERMINAL** | Nothing but characters. Types itself out, scanlines and all |

**STYLE** opens a made-up AirTag that has been following you, drawn in the
current style, with an arrow in each bottom corner: step through the styles
the way OUTFIT steps through outfits (each one is kept as you land on it),
and tap anywhere else to go back. The page's other two rows:
**OPEN WITH ANIMATION** (each style's opening, or none) and **SUNSET
BEHIND** (the sunset behind the window, or a plain colour). The sunset holds
still: a moving one tore across the screen.

Every skin follows the colour theme: its colours are worked out from the
theme's own, and a theme with a black background keeps it black inside the
window. **DU5K**, a seventh theme, is the dusk the skins were designed in.
The ESP32 CYDs and the C5 boards carry seven of the eleven, for flash: SUNSET
95, SYSTEM 7, GLASS, AMIGA, XP LUNA, AQUA and TERMINAL. The S3 boards carry
all eleven. Screens too small for a window (the T-Watch, the StickS3, the
Cardputer, a CYD turned portrait) always show TRAIL. New boards come up in SYSTEM 7 on the
ESP32 CYDs and GLASS on the S3 boards.

## Alert controls

A detector that cries wolf gets switched off, so there are a few ways to
tell it what you care about. Apart from TYPE FILTER, none of these stop
anything being scanned, counted or logged; they only decide what takes over
the screen.

| Control | Where | What it does |
|---|---|---|
| **IGNORE** | The alert card, or a LOG row | That one device never raises an alert again, and its LOG row wears an IGNORED tag. UN-IGNORE undoes it; Settings → IGNORED lists them all, and under them whatever is snoozed, with the time left and a WAKE button |
| **SNOOZE** | The alert card | The same, for a while: tap it and pick 10 MIN, 30 MIN, 1 HOUR or 4 HOURS from the chips that come up |
| **AUTO SNOOZE** | Settings: OFF, AFTER 5, AFTER 10 | After that many alerts a device has to come 7 dB closer than it ever has before it may interrupt again. Its allowance comes back after half an hour. The alert that uses up the last one says QUIET UNLESS IT NEARS |
| **ALERT FILTER** | Settings: ALL, MED+, HIGH ONLY | The lowest confidence allowed to take over the screen |
| **TYPE FILTER** | Settings | Whole detection types on or off. An off type is dropped, not logged. IBEACON and LISTENER start off; RECORDER starts on |
| **MY ALERTS** | Settings | Up to eight WiFi names of your own to alert on, each with an optional label for the alert card. Plain text catches names that start with it; `*` stands for anything and `?` for one character, so `veh*` catches `veh912` and `veh9??` catches `veh901`. Patterns need at least two fixed characters. A duress wipe clears the list |
| **Watch list** | WATCH on the alert card, or hold a LOG row for its card, then WATCH | When that device turns up you get **LOCKED ON**: a radar scope with its signal and whether it is getting closer, which stays until you tap it. A watched device always gets through AUTO SNOOZE and spam floods. While one is set, Settings shows a **WATCHING** row with its name; tap it to stop watching |
| **RING** | RING on a tracker's alert card, or hold its LOG row → RING IT | On the S3 and C5 boards, for an AirTag, Samsung, Google or Tile tracker: the board connects for a few seconds and asks it to play its sound, then says how it went (RINGING, NO ANSWER, NO SOUND or IT SAID NO). Trackers only beep for strangers while they are away from their owner's phone, so one sitting next to its owner will usually say no. The idea came from JBoHack and Hedge |
| **HUNT MODE** | HUNT on the alert card (a tracker's card opened from LOG has it in SNOOZE's place, next to RING), or hold a LOG row or a SCAN result | A game of hot and cold with the device. The gauge runs from ice blue (far) to red (in your hand) and says RIGHT HERE, CLOSE, NEARBY or FAR OFF with the signal in dBm; the edge of the screen glows the same colour and beats faster as you close in. The line on top says GETTING WARMER, GETTING COLDER or HOLDING STEADY, then QUIET or LOST with the seconds when the device stops talking. **YOUR TRAIL** is the last minute as footprints, with a flag where the signal was best and how long ago you stood there. **TURN** finds a direction without a compass: hold the board to your chest and turn right, once round, with the hand on the screen (8 seconds, up to 24 for a tag that rarely speaks). Your body blocks the signal behind you, so it can point at the loudest side, or say NOT SURE when there isn't one. The arrow counts from where you faced at the start, so go straight away: the board can't tell when you move. Get there and **FOUND IT!** shows your time, the signal from start to finish, how many turns it took and your best time; a tracker can be rung from there on boards with RING. While the screen is up the board stays on that device's WiFi channel, and the screen doesn't dim. Boards with a speaker (or the watch's buzzer) can **click**: faster and higher as you get closer; the little speaker in the title row (CLICKS on the smallest screens) turns it on and off. While a hunt runs, the HUNTING pill on the main screen takes you back to it; STOP HUNT ends it, and so does a tap on the **HUNTING** row in Settings. A phone changes its Bluetooth address every 15 minutes or so: hunting one picked from SCAN, the board notices when it goes quiet and a new one of its kind turns up, and asks whether to follow it |
| **Phone labels** | SCAN → BLE | Devices that give no name are labelled from their broadcast when it says what they are: (iPhone?), (Android?), (Samsung?), (AirPods?), (Apple). Best guesses, hence the question marks. iPhones never broadcast their own name over Bluetooth |
| **Spam floods** | Automatic | A storm of fake tags (piles of addresses heard for a moment and never again) gets one alert with a SPAM: N FAKE TAGS banner, then quiet logging until it dies down |
| **HEADS-UP** | Settings → SQUACHMESH | Serious catches from your squad's boards arrive as a banner; see [SquachMesh](#squachmesh) |

## Security and privacy

**Settings → SECURITY** puts a PIN on the board: 4, 6 or 8 digits, with
LOCK AT BOOT, AUTO-LOCK (when the screen sleeps, or after 1 to 30 idle
minutes), ALERTS LOCKED (what an alert shows while locked: FULL, TYPE ONLY
or NONE) and WIPE AFTER 10 wrong guesses. LOCK AT BOOT starts on when you
set your first PIN, so pressing reset or pulling the cable does not unlock
the board. It says plainly what it is for: people at the table, not someone
with a USB cable.

A **DURESS PIN** is a second PIN of the same length. Typed at the lock
screen, it erases the squad phrase and messages, the ignore list, the saved
WiFi passwords, the list of devices seen on several days, the LoRa DM keys
and the names heard on LoRa, and the log (in flash and on the SD card, and
the watch's GPS log), then restarts quietly, with the status light dark and no splash, and
comes back unlocked on the main screen. To anyone watching, it was an
unlock.

**PRIVACY MODE** (Settings → SYSTEM) is for filming and screenshots:
addresses show as `AA:BB:CC:XX:XX:XX`, and device and network names are cut
to three characters. It changes the screen only; nothing stored changes.

## Power

- **POWER SAVER** (Settings): the LOW POWER master switch, then SCREEN
  TIMEOUT, DIM TO, IDLE FRAMES and IDLE AFTER (a slower frame rate once
  nothing is happening), CPU CLOCK and WAKE ON ALERT.
- **SCREEN CARE** (fork, at the bottom of POWER SAVER, whatever LOW POWER
  says), against burn-in: **PIXEL SHIFT** (on by default) moves the
  top-corner icons and the buttons a pixel round a small circle every two
  minutes; **DIM WHEN IDLE** dims after 2 to 30 minutes untouched, the desk
  clock included; **NIGHT DIM** dims after a minute untouched between set
  hours (needs the clock); **SCREEN WIPE** runs six seconds of full-screen
  colour hourly, every 4 hours or at 3 AM, on the main screen or the desk
  only, never over an alert. Alerts wake the dims when WAKE ON ALERT is on.
- **CHARGE MODE** (Settings, or hold **BOOT** on the CYD boards): radios,
  status light and screen off while it charges.
- **BOOT** on the CYD boards: a short press turns the screen off, and
  only another press turns it on (**POCKET MODE**: a touch won't, so a
  board in a pocket stays dark). Alerts still light it for their card,
  then it goes dark again. On the T-Deck Plus, hold the **trackball** down
  for 2 seconds instead; a press of it wakes the screen.
- **The battery lamp** on the Freenove ESP32-S3 2.8" and 3.5" and the
  T-Watch: a lava lamp under the menu button, filled to the charge.
  Bubbles and a rainbow on the cable, a flicker under 10%. Boards with no
  battery don't show one. **Settings → APPEARANCE → LAVA LAMP** turns it
  off; TERMINAL MODE shows the battery in the LOG's title bar instead.
- **POWER OFF** on the Freenove ESP32-S3 2.8" and 3.5": hold **BOOT** for three
  seconds; press it to turn the board back on. (CHARGE MODE is on the
  Settings list there.) A short press is POCKET MODE.
- **The speaker** on the Freenove ESP32-S3 2.8" and 3.5", the T-Deck Plus, the Tab5, the StickS3 and
  the Cardputer ADV: SOUND in Settings opens a page with six sound sets, a
  pick for each kind of alert, how often it may speak, and a separate switch
  and volume for movies and bumpers. OFF until you turn it on. Quiet at night
  and while the screen is dimmed, except for a watch-list hit.
- **BATTERY** (Settings → SYSTEM) on the Freenove ESP32-S3 boards, the
  Marauder V8 and the T-Deck Plus: the charge as a percentage and a voltage,
  or NONE with no battery plugged in.
- **LAST RUN** (Settings → SYSTEM): how long the previous power-up lasted.

## On the watch

The LilyGo T-Watch S3 and S3 Plus run the whole firmware on a
240×240 screen, plus a few things only a watch needs. They live under
**WATCH SETTINGS**, the first row in Settings.

- **The crown** turns the screen off and only the crown turns it back on
  (POCKET MODE), and alerts buzz on your wrist
  (BUZZ: OFF, HIGH, MED or LOW).
- **LoRa**, on both models and receive only: Meshtastic and MeshCore at
  once, with public channels decoded into **LORA CHATS**, one tab per
  network. **LORA** picks BOTH, MESHTASTIC, MESHCORE, LORAWAN (operator
  alerts only, no mesh chats) or OFF, and the band (EU 868, US 915 or AU 915)
  follows your time zone. A LORA NEW pill on the main
  screen says something arrived. The radio research behind it is in
  [docs/LORA.md](docs/LORA.md).
- **TAGS + RINGS**: LOG ONLY by default, so trackers and Ring cameras are
  logged without waking the screen or buzzing. ALERT puts them back.
- **BATTERY** and **CHIP TEMP** at the top and bottom of WATCH SETTINGS are
  readings: the charge, and the chip's temperature in °C.
- **Wardriving**, S3 Plus only: **WARDRIVE** opens the WARDRIVE page (see
  [Wardriving](#wardriving)). WiFi networks (with their security) and
  Bluetooth devices are logged with position, altitude and accuracy while
  there is a fresh fix, kept in the watch's own flash across restarts.

## Wardriving

On the boards with a GPS -- the T-Deck Plus, the T-Watch S3 Plus, the
Cardputer ADV with its Grove GPS, the Marauder V8, the Freenove S3 GPS
builds and a CYD with a GPS wired on -- **WARDRIVE** in Settings (WATCH
SETTINGS on the watch) opens a page of its own:

- **WARDRIVE** switches the GPS and the log on together. Only sightings made
  with a fresh fix are kept.
- **GPS**: the fix, the satellites, or why there is none yet.
- **THIS DRIVE**: networks and Bluetooth devices written since it was turned on.
- **FILE** (SD boards): the WiGLE file this drive is writing, `/wigle-YYYYMMDD-HHMM.csv`.
  **KEPT** (the watch): how much of its flash log is used.

**Getting it to WiGLE.** Every board can go through the web flasher:
**UPLOAD TO WIGLE** under AFTER INSTALLING takes your API name and token
from [wigle.net/account](https://wigle.net/account) and sends files straight
from the page to WiGLE: the watch's log from DOWNLOAD WIGLE FILE, or the
`wigle-*.csv` files off an SD card. Nothing passes through the flasher's site,
and the name and token stay in your browser only if you tick the box.

The S3 boards with room for it -- **T-Deck Plus, T-Watch S3 Plus and the
Freenove S3 GPS builds** -- upload by themselves. **SEND KEY TO MY BOARD** on
the same panel gives the board your key over the cable, once. Then the
WARDRIVE page has:

- **UPLOAD NOW**: pauses the radios the way a WiFi update does, joins the
  strongest saved network (SETTINGS > WIFI NETWORKS), and sends what is new
  over HTTPS. The SD boards send each finished drive's file and move it to
  `/wigle-sent`; the watch sends what it has kept since its last upload.
- **AUTO UPLOAD**: ON CHARGER does that by itself, at most every half hour,
  when the board is on the charger, on the main screen and untouched for a
  minute.
- **WIGLE KEY** (whose it is) and **LAST UPLOAD** (when, and how many rows).

The CYDs do not have the room for HTTPS, so their page says to upload from
the web flasher. A duress wipe forgets the key along with the
logs.

## The status light

The RGB LED on the back of the 2.8" CYD (on the front of the RL Phantom, and
a WS2812 on the Freenove ESP32-S3 2.8")
tells you what the screen is doing without the screen. A slow breathe in the
theme's colour when nothing is happening; three flashes and a hold in the
detection's own colour when something is, for as long as the alert card is
up; a double-blink for an unread message; a blip when a squad member walks
on; cyan while an update downloads and green or red for how it went. It goes
dark on the lock screen and through a wipe, so a duress restart looks like any
other restart from the back too.

**Settings → APPEARANCE → STATUS LIGHT**: the master switch, alerts and
messages on or off, idle breathe or solid or off, an idle colour that follows
the theme, the background, or one of nine fixed colours, brightness in seven
steps, and a TEST row that plays the lot in six seconds. Boards whose LED pins
have not been checked (the AWOK and the 3.5") compile it out and say so on
that screen.

## SquachMesh

> **Work in progress.** It is in this release because it works — two boards
> find each other and each draws the other's Squachy — but it has had days of
> testing, not months. Both halves are **off** until you turn them on, and one
> of them costs you something; the device asks before it lets you near the
> switch.

<p align="center">
  <img src="docs/squachmesh.gif" width="640"
       alt="Two SquachWatches in range of each other. One Squachy walks in, they greet each other, and the pair stand around talking.">
</p>

Two SquachWatches in range of each other notice, and each one draws the
other's Squachy as a visitor. He walks in, they high five, they stand around
talking — now and then breaking into one of the thirty-odd emotes on their
own, a pie fight, a coin toss, a selfie, a dance-off, the same one on both
screens with the same result — and he goes home when the other board does.
His outfit, his shades and his name all travelled over the air in a
twenty-byte BLE advert. The name is one row, **NAME** under SQUACHMESH: a
curated one until somebody types one on the payphone, where **SHUFFLE**
steps through the curated list for anyone who would rather not type.
Whichever it is, the visitor wears it on a sticker on his chest.

**Goblins visit too.** A [Network Goblin Scout](https://github.com/skizzophrenic/SquachWatch-CYD/issues/37)
goblin in range walks in when no Squachy is visiting: a high five (he has to
jump for it), his name and level over his head, a sack of loot that grows
with his hoard, a hat if he wears one, and a bit of chat. He stays about 45
seconds, says goodbye, and the same goblin is not hosted again for half an
hour. A goblin is never a detection: nothing about him is logged or kept.
SQUACHMESH's DETECT switch and CROWD NONE turn goblins off with the squad.

That was where it started. Since then the squad has picked up
[messages](#messages), and thirty-five emotes you can send from the message
screen; a **CROWD** setting that puts up to eight boards on screen
together, roaming rather than standing in line;
joining [without typing](#joining-without-typing); a roster and a fox hunt;
[UPDATE SQUAD](#updating-the-squad), one board telling the rest to update;
and **HEADS-UP**. That last one means a serious catch on your board (Flock,
Axon, a skimmer, Raven, a plate reader, a deauth flood, an evil twin or
hacking gear; never trackers) shows on your squad's screens as an amber
banner for eight seconds, at most once a minute. HEADS-UP in the SquachMesh
menu switches it off.

It is deliberately not a network. No pairing, no connection, no
acknowledgement, no retry — a broadcast that says who is here, and anybody in
earshot may or may not catch it. A peer is recognised inside the scan callback
and returns before the signature tables ever see it, so two of these can never
set each other off.

**Settings → SQUACHMESH**, and it asks first. `DETECT` is receive-only: you
see other people's Squachys and broadcast nothing at all. `TRANSMIT` is the
half that makes you visible, and a full-screen warning stands in front of that
menu spelling out what goes out, how often, and what somebody with a scanner
can reconstruct from it — a fixed address that never changes is a trail of
where you have been. Nothing is transmitted until you have read that and
chosen YES.

That warning is not a formality. Broadcasting a stable identifier at strangers
is the exact behaviour this device exists to catch other people's hardware
doing. Offering it is defensible; switching it on quietly would not be.

### Messages

<p align="center">
  <img src="docs/squachmesh-messages.gif" width="640"
       alt="A visiting Squachy sends a typed message that lands in a red speech bubble; a ready-made reply is chosen, confirmed and sent, the visitor answers, and the phrase picker shows its big alphabet and word list.">
</p>

Two SquachWatches that share a five-word phrase can message each other: one
of 24 ready-made lines, or up to 48 characters typed on the payphone or the
QWERTY board. A message arrives as a **red** bubble with the sender's name in
it, so it is never mistaken for the Squachys' own chatter, and nothing is sent
until you have confirmed it.

**Settings → SQUACHMESH → MESSAGES**, then **PHRASE**: one of you ROLLs five
words and reads them out, the other ENTERs the same five. Setting a phrase
freezes the screen for about three seconds on purpose — it is 20,000 rounds of
PBKDF2, which every guess at your phrase has to pay too. A seven-card tutorial
runs the first time MESSAGES is switched on, and the **?** on the message
screen replays it; it never transmits anything.

Messages are AES-128-CCM, keyed from the phrase, with a nonce that cannot
repeat even across a crash, and every board checks its cipher against frames
made by an independent implementation at each boot. What stays visible is
that you sent something, and when: the contents are encrypted, the fact of a
message is not.

### Joining without typing

<p align="center">
  <img src="docs/squad-invite.gif" width="640"
       alt="Two boards side by side: one taps ADD TO SQUAD, the other's board asks and accepts, both show the same four digits, the phrase goes over, and the second board is in without typing anything.">
</p>

The typed phrase is the reliable way in and always will be. The convenient
way is **ADD**, beside INVITE and HUNT on the SQUAD screen (the **+N** next to
a visitor). Pick a board in range and tap it; their board asks them whether
they want in. Both screens then show the same four digits, which the two of
you compare out loud, and the phrase goes across sealed under a key that
exists for that one exchange and no other. The digits are derived from both
boards' keys, so a third board in the middle pretending to be each of you to
the other leaves the two screens disagreeing — say NO and nothing was sent.
The new member's board answers with a sealed hello the moment it has the
phrase, the inviter's shows **ADDED**, and both drop back to the main screen
on their own. If nothing comes back, the inviter's screen says so and offers
to show the phrase for typing.

Boards that have shown they hold your phrase read **MEMBER** on that screen,
and ADD only offers itself to strangers. Anyone with the phrase can invite
anyone; the phrase is the membership, and leaving somebody out means a new
phrase on every board.

### Your squad

**Settings → SQUACHMESH → SQUAD** is the roster: everybody who has ever been
heard holding your phrase, here or not, up to sixteen, kept across restarts.
Each member shows in the outfit from their latest advert, with how many
separate times you have met, those in range first. INVITE works when they
are here, AWAY says when they are not, and FORGET drops them after asking
once; they come back the next time they are heard with the phrase. A new
phrase clears the roster, because a new phrase is a new squad.

### Fox hunt

**HUNT** on either SQUAD screen aims HUNT MODE's signal gauge at that board.
It is the same meter the detector uses for a tag: no compass, so you turn
your body and walk toward where the needle does not fall. Two readings in a
row at arm's length and the gauge says **CAUGHT!**, Squachy bounces, and the
light on the back flashes green. The fox needs TRANSMIT on; the hunters need
DETECT on, which they have if they can see the SQUAD screen at all.

**SHOW PHRASE** on the PHRASE screen is on by default. Off, the five words
become dashes, the board never prints them, and the only way into the squad
from that board's side is ADD TO SQUAD, in person.

### Smaller things

- **CROWD** in the SquachMesh menu: NONE (no visits or crowd on the main
  screen; the squad badge, messages and heads-ups carry on), ONE (the
  ordinary visit, one guest at a time) or UP TO 3 to UP TO 8 (the roaming
  crowd). The desk has its own copy on the DESK SETTINGS page.
- **The inbox.** The SQUAD screen keeps the last few messages beside the
  visitor, newest first; tap one to reply. They live in memory only and are
  gone after a restart.
- **Arrows on NEARBY.** Each device shows a green up-arrow when it has come
  closer since its last reading and a red down-arrow when it has moved away;
  under four dB of change shows nothing, which is what a still device does.
- **First of its kind.** The first time this board ever catches a type, the
  card says so and Squachy marks the occasion when you get back to him.
- **FILL on the message screen.** Eight openings that end in a blank, MEET AT,
  I'M AT, BACK IN and the rest; pick one and the keyboard opens with it typed.
- **Read receipts.** When a squad member opens your message their board says
  so, and yours shows a READ toast with their name. A reader with TRANSMIT off
  can't send one, so you see sent and never read, which is the truth.
- **Banter about something.** Two Squachys now talk about the weather on
  screen, what was caught earlier, each other's outfits, how many times
  they've met, the squad's size, and the length of the day, one exchange in
  three, when there's something to say.

### Updating the squad

**Settings → SYSTEM → UPDATE FIRMWARE → UPDATE SQUAD** tells every board in
range with your phrase to install the version this one is running. Each of
them shows a thirty-second countdown with SKIP, joins WiFi, installs the
signed release from this fork's site, restarts, and reports back by name to
the board that asked. The sender can share its own saved network with the
nudge, sealed with the phrase; the receiving boards use it once and forget it.

A board listens because it holds your phrase, which is the same trust it
already gives you for messages and the invite; **REMOTE UPDATE** on its
SECURITY screen turns that off for anyone who wants it off. A locked board
ignores the whole thing regardless. So the order on release day is: update
one board by hand, then UPDATE SQUAD from it.

## Squachy's extras

None of this finds anything. All of it is why you leave him on.

| What | Where | |
|---|---|---|
| **THEME** | Settings → APPEARANCE | Seven palettes: VAPRW4VE, CYB3RGR33N, AMB3RTERM, BUBBL3GUM, GH0ST, BL00D and DU5K, the dusk the alert card skins were designed in |
| **ALERT CARD** | Settings → APPEARANCE | The alert card's window: TRAIL or one of eleven operating-system skins, picked from a live card with arrows; whether it opens with its animation; the sunset behind it or not (see [Alert card skins](#alert-card-skins)) |
| **BACKGROUND** | Settings → APPEARANCE | Ten animated scenes: DIGITAL RAIN, STARFIELD, FLYING TOASTERS, AQUARIUM, TERMINAL LOG, FIREFLIES, FIRE, SNOWFALL, THE GIBSON (drawn from your own log) and SYNTHWAVE. On the Freenoves and the T-Deck four more: WATERFALL (a live waterfall of the 2.4 GHz band from the board's own WiFi channel activity), SERVER ROOM, ARCADE and PIPES. Some of them hide things. A tap at the left or right edge of the main screen changes it too |
| **SEASONAL** | Settings → APPEARANCE | AUTO: from December 1 to 26 the main screen snows, three strings of lights hang across the top (the bulbs are the detection colours, and one flares at each new catch) and he wears a Santa hat over any outfit. The first time it comes on each year a HOLIDAY MODE card offers KEEP IT or TURN OFF. OFF keeps December plain. It needs the board to know the date |
| **LOCK BACKGROUND** | Settings → APPEARANCE | ON stops edge taps from changing the background, on the main screen and the desk |
| **OUTFIT** | Settings → APPEARANCE | Pick from the costumes he has earned; see [Every outfit](#every-outfit) |
| **SQUACHY** | Settings → APPEARANCE | DRAWN or 3D, on the ESP32-S3 boards with extra memory and the Tab5. His 21 outfits in 3D are an art pack: **ADD ART PACKS** on the flasher page puts it on a T-Deck, Wio, MeowKit or Freenove S3 (the Tab5 has it built in), and a WiFi update keeps it fresh. Without the pack he is drawn whenever he is dressed |
| **SIZE** | Settings → APPEARANCE | How big he is drawn: SMALL, MEDIUM or LARGE |
| **SHADES COLOR** | Settings → APPEARANCE | The tint of his shades. CYAN to start; PINK, GREEN and PURPLE come as you pet him (10, 25 and 50 pets) |
| **AURA** | Settings → APPEARANCE | Once he is a Legend: LIT or OUT for his flame aura |
| **DETECTIONS** | Settings → APPEARANCE | XP puts the counters along the top as taskbar buttons, one per kind in range (tap one for the closest); CLASSIC brings back the full counter rows |
| **PET** | Settings → APPEARANCE | Someone to keep him company, once earned: VAPOR SHAGGY, THE YETI, C1iPPY, T0@$TY, BALL & CHAIN, M3@ty (knock on the igloo in the snow) or MOTHMAN |
| **FONTS** | Settings → APPEARANCE | A slider for each kind of text: MENUS, TEXT, BUTTONS, BUBBLES, PETS and the XP TILES, each as far as your screen can go. Tap a label to switch it between PIXEL and SMOOTH. The preview box shows the one you just moved |
| **CRYPTID FIELD GUIDE** | Settings | A page for every cryptid he has found, and a clue for the ones he has not. EQUIP puts a found one out as his pet |
| **SQUACHY-DEX** | Settings | A card per detection type: lore, habitat, radio, rarity, and your own record with it. Whatever you catch most, ten or more, becomes his nemesis |
| **RANDOM ENCOUNTERS** | Settings → FIELD JOURNAL | Every so often something turns up on the main screen: a stranger Squachy, a wandering goblin, your last catch on little legs, the pet's zoomies, a giant Mothman over the horizon, a lost WiFi signal to tap home, an evil twin, a UFO, or -- rarely -- the Elder, who gets his photo taken if you tap him in time. (A tenth, the mimic, only the free roll can find: see below.) The board rolls its own dice every ten minutes of main-screen time, and what it has caught tilts them. On average it is one every hour and a quarter of screen time, never more than four hours. You see the roll: a gold d20 drops in by his feet and shows its number (6 and up is a hit, the rarer the higher, and a 20 is a shiny), so nobody takes a made-up visitor for a SquachWatcher in range. The three that come as visitors fall out of a hole in the sky, boot the die off the screen, and leave by the same hole; somebody really in range walks in from the edge. About one empty roll in four is shown as well: the die lands on a dud and Squachy cannot work out what it wanted. A 1 is worse: it bounces up off the floor and onto his head, and he sees stars. A 20 turns gold with rays behind it, and he cheers. There is also a **FREE ROLL** anybody can make: one is waiting after the update and another turns up after every twelve hours the board has been running (counted across restarts, so pulling the plug earns nothing). Its die sits on the floor by the right-hand edge of the main screen for thirty seconds, then rolls off if nobody has touched it; tap it and it goes up and comes down as an honest d20 that the journal counts (1 to 5 nothing, 6 to 12 COMMON, 13 to 16 UNCOMMON, 17 and 18 RARE, 19 LEGENDARY, 20 a shiny). With no touch screen, press **P** on a Cardputer ADV or T-Deck Plus, or select **FREE ROLL** on the FIELD JOURNAL page, which also says how long until the next one. While the die waits, it now and then rolls over and bumps Squachy's foot, and he boots it off the edge of the screen and back to its spot. And about one time in eight it was never a die: touch it and it opens its eyes, grows teeth and goes for him (**THE MIMIC**, the journal's tenth entry). A shiny one looks it for as long as it is there: sparkles round it and a trail of them behind, the Legend's aura on a shiny Squachy and gold skin on a shiny goblin. Once you have done the unlock-everything hold, **P** plays the next dice scene on demand instead: a miss, a 1, each of the nine the dice pick in turn, a 20, and the mimic. Those are only played, and the journal does not count them. **ENCOUNTERS** sets OFF, RARE, NORMAL or OFTEN; the **FIELD JOURNAL** keeps who has turned up, how often and when, and the shinies (one in 64) |
| **BINGO** | Settings | A weekly card of sixteen detection types. Four in a row is a line, and finished weeks make a streak |
| **SQUACHY'S DIARY** | Settings | Lifetime catches, most caught, first ever catch, best streaks, times petted |
| **SHOW OFF** | Settings | Every pose he knows, back to back, each one named |
| **REPLAY INTRO** | Settings | Runs the first-boot walkthrough again, after asking |
| **RESET STATS** | Settings → SYSTEM | Clears every detection total, after asking. Outfits earned by count lock again; ones you found stay yours |
| **Regulars** | Automatic | A device seen on three different days gets a name, on its LOG row and when he greets it |
| **TERMINAL MODE** | MODE on the main screen (Settings on the StickS3) | Swaps Squachy and the pets for a desktop of windows: a LOG you can sort by time, kind, device or signal (tap a heading, tap again to flip), the AIR graph, COUNTS by kind and the LATEST catch. Tap a picked line again, or LATEST, and its alert card opens; closing it goes back to the terminal. For when you just want a detector (it used to be BORING MODE) |
| **SERIOUS MODE** | First row in Settings, or picked at first boot | The same detector with nobody in it: no Squachy, no jokes, big plain readouts in field, night red or daylight colors. MODE steps through the summary, the live log (TERMINAL MODE's, sorting and all) and the desk. **HOME SCREEN** in Settings picks which of the first two it starts on |
| **SHOW ALL** | Last row in Settings, away from the main screen | Settings opened from NEWSROOM, the desk or TERMINAL MODE lists only what that mode uses. This brings the rest back until you leave |
| **DESK MODE** | MODE on the main screen; its settings in Settings → DESK SETTINGS | The clock, [above](#desk-mode) |
| **NEWSROOM** | MODE on the main screen (S3 boards and T-Deck; not the classic CYDs) | The log as a newscast, with movie night every third episode and films and games from a microSD card, [above](#newsroom) |

And he can be thrown: press and hold him until he notices, drag, and let go
while your finger is still moving. Some of the pets can be thrown too. They
keep count.

He grows up as the lifetime catch count climbs: his fur changes at 25, at
100 and at 500 catches. At 500 he is a Legend, gold, with a sheet of
blue-to-gold flame behind him, and the AURA row appears.

The four backgrounds only the Freenoves and the T-Deck have, drawn by the
firmware in the emulator:

<p align="center">
  <img src="docs/backgrounds-s3.png" width="640"
       alt="Four backgrounds behind Squachy on a 320x240 screen: WATERFALL, a blue waterfall of the 2.4 GHz band; SERVER ROOM, racks of blinking units under a cable tray; ARCADE, cabinets running their attract modes on loud carpet; and PIPES, the old screensaver's coloured pipes filling the screen.">
</p>

## Every outfit

Squachy has twenty-eight costumes, picked in **Settings → APPEARANCE → OUTFIT**.
TANOOKI, UNICORN and, on this fork, the **HOODIE** (from
[SquachEmit](https://github.com/retrodroid32/SquachEmit)) are his from the start.
So are six more on the Freenove boards and the T-Deck: **GHILLIE**, **LAB COAT**,
**LUMBERJACK**, **DJ**, **8-BIT** (he is redrawn in chunky blocks) and
**DISGUISE**. The classic CYDs have no flash to spare for them, so they keep
twenty-two; a visiting Squachy in one of the six shows there as plain Squachy.

Seven are earned by lifetime
catches: TINFOIL at 5, SHADOW at 15, PLUMBER BRO at 25, TALL BRO at 40, SPACE
at 60, BLUE BLUR at 100 and CAPTAIN at 150. The other twelve are hidden behind
things nobody tells you about, most of them on the background they belong
to, and one of those is a punishment rather than a prize. Two of them are
in the animation at the top of this page.

<p align="center">
  <img src="docs/outfits.png" width="880"
       alt="All twenty-eight of Squachy's outfits, rendered by the firmware">
</p>

No fabricated marketing shots, which was the promise here before there was
anything to show. Every panel above was drawn by the firmware, one render
per costume, and the labels are read out of the source rather than typed
next to it — so a renamed or newly added outfit cannot end up captioned
wrongly. Regenerate with `python3 make_gallery.py` in `sim/`.

### Hints for the hidden ones

No spoilers here, only where to look. Each hidden outfit and pet arrived in
a release, and that release's notes drop a hint. Read them on the
[releases page](https://github.com/retrodroid32/SquachWatch-CYD/releases).

| Hidden thing | Hint is in |
|---|---|
| WOLF PELT | v1.5.4 |
| CHROME WING | v1.5.6 |
| VOID EYE, SNOW PARKA | v1.5.16 |
| VAPOR SHAGGY | v1.5.18 |
| SHARK SUIT, THE YETI | v1.13.0 |
| YZZERD, and the aura | v1.27.0 |
| OVER 9000 | v1.28.0 |
| SHAMBLER | v1.29.0 |
| TH3 0N3 | v1.30.0 |
| C1iPPY | v1.31.0 |
| T0@$TY | v1.32.0 |
| STRIPES and BALL & CHAIN | v1.33.0 |
| M3@ty | v1.37.0 |
| MOTHMAN, MOTH HOOD, RED WINGS | v1.47.0 |

Impatient? Some say the button that used to read CLR never forgot what it
was for, and that whoever holds on to it long enough walks away with
everything. Squachy won't confirm it. He won't deny it either.

## Project layout

```
SquachWatch-CYD/
├── platformio.ini
├── README.md
├── LICENSE
├── docs/
│   ├── FAQ.md                    (what it does, hardware, legality)
│   ├── DESIGN.md                 (the contract — single source of truth)
│   ├── BUILD.md                  (friendly walkthrough)
│   ├── PINOUT.md                 (CYD pin map)
│   ├── DETECTIONS.md             (per-signature provenance)
│   ├── CROWPANEL7.md             (the 7" CrowPanel: setup and testing)
│   ├── NM-CYD-C5.md              (the ESP32-C5 board: esptool route, every pin)
│   ├── TAB5.md                   (the M5Stack Tab5: P4 + C6, the radio link, status)
│   ├── CROWPANEL-P4.md           (the 10.1" CrowPanel P4: the Tab5 build on a GT911 panel, radio pins)
│   ├── WAVESHARE-C5-28.md        (the Waveshare C5 2.8": helper chip, touch, pins)
│   ├── LORA.md                   (LoRa research and the decoders behind it)
│   ├── LORA-ADDON.md             (fork: wiring a Wio-SX1262 to the Freenove 2.8" and 3.5")
│   ├── IDEAS.md                  (things worth building, with their cost)
│   └── SQUACHWARE-AESTHETIC.md   (CSS → RGB565 mapping)
├── include/
│   ├── state.h                   (DetectionType, Detection, Confidence)
│   ├── theme.h                   (palette, backgrounds, icons, chrome)
│   ├── signatures.h              (the tables and their lookups)
│   ├── detection.h
│   ├── remote_id.h               (ASTM F3411 decoder)
│   ├── clock.h                   (wall clock: NTP at the boot check, zones, the calendar)
│   ├── ignore_list.h             (per-device alert suppression)
│   ├── status_light.h            (the RGB LED and its rules)
│   ├── meshmsg.h                 (sealed frames: messages, emotes, nudges, invites)
│   ├── squachmesh.h              (the SquachMesh wire format -- read first)
│   ├── settings.h
│   ├── squachy.h                 (the mascot)
│   ├── bangers_font.h            (generated 1bpp display face)
│   ├── cyd_user_setup.h          (TFT_eSPI config for the CYD)
│   └── ui_*.h
├── src/
│   ├── main.cpp                  (setup/loop, state machine, touch)
│   ├── theme.cpp                 (backgrounds, per-type icons, chrome)
│   ├── squachy.cpp               (the mascot, his outfits and his lines)
│   ├── signatures.cpp
│   ├── detection.cpp             (WiFi promiscuous + NimBLE scan)
│   ├── remote_id.cpp
│   ├── clock.cpp
│   ├── ignore_list.cpp
│   ├── pet.cpp
│   ├── squachmesh.cpp            (SquachMesh encode/decode, no radio)
│   ├── meshtalk.cpp              (messages, the squad update, the invite)
│   ├── meshcrypto.cpp            (AES-CCM, PBKDF2, and X25519 for invites)
│   ├── status_light.cpp
│   ├── sd_log.cpp
│   └── ui_*.cpp
├── test/                         (host tests -- `make -C test`, no framework)
└── sim/                          (PC emulator — compiles src/ natively)
    ├── Makefile                  (`make` for the CLI, `make wasm` for the web build)
    ├── *.h                       (Arduino/TFT_eSPI/NVS shims)
    ├── make_readme_demo.py       (renders the animation at the top of this file)
    ├── make_demo.py              (the older background tour)
    ├── make_mesh_demo.py         (renders the SquachMesh clip above)
    ├── make_gallery.py           (renders the outfit sheet above)
    ├── make_fork_gallery.py      (renders the S3 backgrounds, Spectrum, Serious Mode and squad mail pictures)
    ├── make_social.py            (renders the repo's social preview card)
    └── web/                      (the browser build)
```

## License

**GNU General Public License v3.0 (GPL-3.0).** See [LICENSE](LICENSE).

## Credits

- Flock Safety OUI research, and the Flock and Raven signatures added in
  v1.24.0: [@NitekryDPaul](https://x.com/NitekryDPaul),
  DeFlockJoplin, [`colonelpanichacks/flock-you`](https://github.com/colonelpanichacks/flock-you)
  (MIT).
- Axon / skimmer / SSID prefix data: compiled with assistance from
  Gemini (Google), expanded against public sources.
- 178 camera and glasses makers' OUIs, four camera company IDs and the
  HeyCyan glasses UUID: based on MaxIntel Scout by Ned Walsch,
  maxintel.org (MIT).
- The Cardputer Zero app (PR #159): **Bratag-labs**, with **apeacock**.
- Signatures added in v1.54.0 (police video, plate and traffic cameras,
  Verkada and Axis Bluetooth, Teal and Shield AI drones, Snap, GoPro,
  Insta360, PLAUD, wardrivers): identifiers from the open detectors listed
  in [docs/DETECTIONS.md](docs/DETECTIONS.md), including
  [OUI-SPY](https://github.com/colonelpanichacks) by **colonelpanichacks**,
  checked against the IEEE and Bluetooth SIG registries. Wardriver
  detection was asked for by **bakerandrewc** (#202).
- Seeed Studio Wio Tracker L2 Pro port (PR #170): **valleytechsolutions**.
- ALLEY CAT, the cat, her alley, her box and her words: pixel art by
  **Alley Cat**, used with her permission.
- CHARGE MODE's battery gauge and voltage (PR #168): **MisterLotto**.
- LCDwiki ES3N28P build, and the silent-touch fix for the Freenove S3
  builds (PR #178): **kevinelliott**.
- AirTag manufacturer-data format: public Apple FindMy spec. The AirTag
  payload check is ported from [nyanBOX](https://github.com/jbohack/nyanBOX)
  by **jbohack** (MIT).
- RING, making a tracker play its sound: the idea came from **JBoHack**
  and **Hedge**. The sound commands are the ones
  [AirGuard](https://github.com/seemoo-lab/AirGuard) (seemoo-lab) documents.
- AWOK 2.4" board port (ESP32-Marauder V6.1 hardware): **bkbroiler**,
  who did the actual pin-mapping and shared-bus touch-calibration work
  that made this board possible.
- Elecrow CrowPanel Advance 7.0 port, the ESP32-S3 WiFi fix that keeps the
  S3 boards from waking up deaf, and the LoRa radio driver and every decoder
  on the T-Watches: **DH5DAX**.
- RockBase NM-CYD-C5 port, and its 5 GHz scanning: **quietradio**.
- GPS and wardriving to the SD card on the CYD, and the SD log's dates
  (PR #46): **jotra7**. The Marauder V8 wardrives with it.
- The Marauder V8 itself, and the Marauder project it comes from:
  **justcallmekoko**. HUMAN SENSING's motion model is ported from
  [ESP32Marauder](https://github.com/justcallmekoko/ESP32Marauder)'s
  CsiMotionModel (MIT).
- SPECTRUM's raw radio capture: from
  [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) by **ESPARGOS**
  (GPL-3.0-or-later).
- Freenove ESP32-S3 Display 2.8" port: **greasy-electronics**.
- Freenove 3.2" pin work: **DevOpsDAdams**.
- 3.5" capacitive (ESP32-3248S035C) build: **VV-B0Y**.
- Waveshare ESP32-C5-Touch-LCD-2.8 port: **bobsdinner-cell**.
- Waveshare ESP32-C5-Touch-LCD-3.5 port and its LC76G GPS: **slickrick773**.
- The E32R28T build with its battery reading: **phreakmonkey**.
- Meshtastic channels with 32-byte keys: **rbales79**. The Meshtastic Turbo
  presets: **Bandicoot**.
- The emulator building on macOS, and its incremental build: **aroth**.
- Testing every single build, boot loops and green skies included: **Houdini**.
- Goblin visitors: **MostlyWithinSpec**, maker of Network Goblin Scout, who
  published the goblin beacon format in issue #37 so a goblin could visit a
  Squachy. The goblin drawn here is our own.
- Bug reports that found real bugs: **rrahmani** (Remote ID never caught a
  real drone; photos and a diagnosis of the 3.5" drawing half its screen
  twice), **bradshapiro59** (phantom Flock alerts from garbage Bluetooth
  names; Bluetooth addresses printed back to front) and **philchamp51**
  (that same 3.5" bug).

## Status

**Shipping.** Releases are cut by pushing a `v*.*.*` tag; the flasher above
is rebuilt and redeployed by the same CI run, so the web flasher always
matches the newest release.

Detection is reliable for the high-priority targets (Flock, Axon, skimmer,
camera glasses). Remote ID and iBeacon are exact-format matches. Raven,
generic ALPR and the Google tracker network are best-effort — see
[docs/DETECTIONS.md](docs/DETECTIONS.md) for per-signature provenance and
the confidence each one earns.

Verified on real hardware. There is also a PC emulator in `sim/` that
compiles the actual `src/` against shims, and a host test suite in `test/`
(`make -C test`) covering the decoders, the signature tables and the
emulator's own fidelity to the display library.
