# LoRa add-on for the Freenove ESP32-S3 2.8" and 3.5"

The Freenove boards have no LoRa radio. Wire a **Seeed Wio-SX1262**
(SKU 114993390, the module with the IPEX antenna connector) to the spare
connector pins and the firmware finds it at boot: the LORA rows appear
under Settings > SYSTEM, the pink LORA pill on the home screen, and the
LORA page, chats and Meshtastic / MeshCore messaging work as on the
T-Deck Plus. With nothing wired on, every LoRa row and page stays hidden
and the board runs as before.

Same firmware either way: the `freenove-s3-40mhz`, `freenove-s3-35` and
`freenove-s3-35-40` builds. The GPS builds (`*-gps`) leave it out, since
the GPS module takes the same UART pins.

## Before you power it

- **Antenna first.** Never power an SX1262 with no antenna on the IPEX
  connector: a send into nothing can damage it. Use a 915 MHz antenna for
  US / AU / NZ (868 MHz for EU).
- **RF_SW to 3.3 V.** The Wio-SX1262's RF switch is set by the radio's DIO2
  (RadioLib does this) together with its RF_SW pad, which must be tied
  high. Solder RF_SW to the module's 3V3.
- 3.3 V only. Do not take the module's supply from a 5 V pin.

## Freenove 2.8" (FNK0104) -- six signal wires

The four-pin I/O connector (IO2, IO3, IO14, IO21), the UART connector
(TX 43, RX 44), and power from the I2C connector (its IO15/IO16 are the
touch panel, leave them alone).

| Wio-SX1262 | Freenove 2.8"          |
|------------|------------------------|
| SCK        | IO2  (I/O port)        |
| MOSI       | IO3  (I/O port)        |
| BUSY       | IO14 (I/O port)        |
| DIO1       | IO21 (I/O port)        |
| NSS / CS   | TX (GPIO43, UART port) |
| MISO       | RX (GPIO44, UART port) |
| 3V3        | 3.3V (I2C port)        |
| GND        | GND                    |
| RESET      | not wired              |
| RF_SW      | 3V3 on the module      |

The LoRa pages are laid out for a 320x240 screen, so the 2.8" turns on its
side while one of them is open and back when you leave. Your saved
rotation is not changed.

## Freenove 3.5" (FNK0104N) -- four signal wires (experimental)

Only four spare pins: the I/O port's IO45 and IO46 and the UART port's TX
and RX. The I2C port's IO38/IO39 are the touch panel.

| Wio-SX1262 | Freenove 3.5"          |
|------------|------------------------|
| SCK        | IO45 (I/O port)        |
| MOSI       | IO46 (I/O port)        |
| NSS / CS   | TX (GPIO43, UART port) |
| MISO       | RX (GPIO44, UART port) |
| 3V3        | 3.3V (I/O port)        |
| GND        | GND                    |
| BUSY, DIO1, RESET | not wired       |
| RF_SW      | 3V3 on the module      |

With no BUSY line the firmware waits the datasheet's time after each
command instead of watching the pin, and with no DIO1 it asks the radio for
news every few milliseconds instead of taking an interrupt. Expect it to
hear a little less than the 2.8" does. IO45 and IO46 are strapping pins the
chip reads at reset; they carry SCK and MOSI, which the module only
listens on, so it cannot hold them at boot. If the board ever fails to
start with the module attached, unplug SCK/MOSI, boot, and tell us.

## Checking it

The quick check: the LORA rows show up under Settings > SYSTEM, and
Settings > DIAGNOSTICS has a LORA line: the chip and its oscillator when it
is working, "no module (none wired on)" when nothing answered, or
"SX126x found, setup failed (err N)" when the chip answered but would not
start (RF_SW or the TCXO). For more, the USB console (115200) at boot:

    [lora] slot: BUSY fell after reset; version register "SX1261 V2D 2D02" -> an SX126x
    [lora] begin with TCXO 1.8 V: err 0, device errors 0x000

"no module" means the version read failed: check SCK, MOSI, MISO, NSS and
power. "setup failed" usually means RF_SW or the TCXO.

Region, presets, your node name and TX power are in the LORA page's
SETTINGS. TX is off until you set a power.
