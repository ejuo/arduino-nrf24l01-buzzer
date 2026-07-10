# Arduino nRF24L01 Game-Show Buzzers

[Русская версия](README.ru.md)

[![Arduino CI](https://github.com/ejuo/arduino-nrf24l01-buzzer/actions/workflows/arduino.yml/badge.svg)](https://github.com/ejuo/arduino-nrf24l01-buzzer/actions/workflows/arduino.yml)

A wireless quiz-buzzer system for Arduino Nano and nRF24L01 radios. One
master controls the round and several buzzer units compete to be first. The
first valid button event locks the round, lights the winner's LED, and asks a
DFPlayer Mini on the master to play the track assigned to that buzzer.

[![Demonstration video](https://img.youtube.com/vi/Z5ptBCR-Z2o/0.jpg)](https://youtu.be/Z5ptBCR-Z2o "Arduino Buzzer Game Show")

## Important upgrade note

Protocol version 1 is not compatible with the original two-byte shared-address
firmware. Reflash the master and every buzzer together. Buzzer IDs are now
restricted to `1` through `254`; `0` is invalid. Value `255` is used only by
the no-ACK round-commit broadcast and is rejected as a physical buzzer ID.

## Repository layout

```text
.
├── .github/workflows/arduino.yml       # clean Arduino CLI builds
├── libraries/NF24BK/
│   ├── library.properties              # local Arduino library metadata
│   └── src/
│       ├── NF24BK.h                    # protocol and shared declarations
│       └── NF24BK.cpp                  # radio, address, and debounce helpers
├── NF24-BK-MASTER/
│   ├── NF24-BK-MASTER.ino
│   └── platformio.ini
├── NF24-BK-BUZZER/
│   ├── NF24-BK-BUZZER.ino
│   └── platformio.ini
├── Master-Circuit.jpg
├── Buzzer-Circuit.jpg
└── Makefile
```

The sketches include the shared code as a normal local Arduino library:

```cpp
#include <NF24BK.h>
```

No absolute paths or copied mutable message objects are required.

## Verified toolchain and dependencies

| Component | Version used by CI or local verification |
| --- | ---: |
| Arduino CLI | 1.5.1 |
| Arduino AVR Core | 1.8.8 |
| RF24 by TMRh20 | 1.6.1 |
| DFRobotDFPlayerMini | 1.0.6 |
| EEPROM | 2.0, bundled with Arduino AVR Core |
| PlatformIO Core | 6.1.19 |
| PlatformIO Atmel AVR platform | 5.3.0 |

The target is an Arduino Nano with an ATmega328P at 16 MHz. The source uses
only AVR-compatible C++11 features and does not allocate dynamic memory.

## Clean build with Arduino CLI

From a clean checkout, install the pinned core and libraries:

```sh
arduino-cli core update-index
arduino-cli core install arduino:avr@1.8.8
arduino-cli lib install RF24@1.6.1 DFRobotDFPlayerMini@1.0.6
```

Compile both sketches from the repository root. `--libraries` must point to
the collection directory named `libraries`, not directly to `src`:

```sh
arduino-cli compile --clean \
  --fqbn arduino:avr:nano:cpu=atmega328 \
  --libraries "$PWD/libraries" \
  "$PWD/NF24-BK-MASTER"

arduino-cli compile --clean \
  --fqbn arduino:avr:nano:cpu=atmega328 \
  --libraries "$PWD/libraries" \
  "$PWD/NF24-BK-BUZZER"
```

The equivalent shortcuts are:

```sh
make arduino-setup
make arduino-build
```

For a classic Nano or clone with the old bootloader, use
`FQBN=arduino:avr:nano:cpu=atmega328old` when running the Make target.

## Build and upload with PlatformIO

```sh
pipx install platformio==6.1.19
make build
make devices
```

Connect one Nano at a time and upload the matching firmware:

```sh
make upload-master PORT=/dev/cu.usbserial-XXXX
make upload-buzzer PORT=/dev/cu.usbserial-XXXX
```

The default PlatformIO environment uses the classic Nano bootloader. Add
`ENV=nano_new` for a newer official Nano bootloader:

```sh
make upload-master ENV=nano_new PORT=/dev/cu.usbserial-XXXX
```

For an older Nano with an ATmega168/168P and the 19,200-baud bootloader, the
buzzer project also provides `ENV=nano_168`:

```sh
make upload-buzzer ENV=nano_168 PORT=/dev/cu.usbserial-XXXX
```

## Assigning buzzer IDs

Set a different compile-time ID in every physical buzzer:

```cpp
constexpr uint8_t kBuzzerId = 9;
```

The value is in `NF24-BK-BUZZER/NF24-BK-BUZZER.ino`. Add the same ID to the
master allow-list in `NF24-BK-MASTER/NF24-BK-MASTER.ino`:

```cpp
constexpr uint8_t kBuzzerIds[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
```

The buzzer build rejects IDs outside `1..254` at compile time. The master
checks its list for invalid or duplicate entries at startup and will not arm
if the list is invalid. Software cannot detect two physical buzzers that were
accidentally flashed with the same otherwise-valid ID, so verify the labels on
the real units.

## Radio addressing

All radios use channel `76`, 1 Mbps, 16-bit CRC, a fixed four-byte payload,
and bounded hardware retries. Addressed traffic uses Auto-ACK.

| Direction | Address model |
| --- | --- |
| Buzzer to master | Every buzzer writes to the shared five-byte master address `{0xA1, 'M', 'S', 'T', 'R'}`. |
| Master to buzzer | Buzzer `N` listens on `{N, 'B', 'Z', 'R', 0x01}`. The master selects that address immediately before a unicast command. |
| Round commit broadcast | Prepared buzzers also listen on `{255, 'B', 'Z', 'R', 0x01}` with Auto-ACK disabled on that pipe. |

The unique downlink address prevents several buzzers from sending simultaneous
Auto-ACK responses to one master command. Reset prepares each configured
buzzer with bounded unicast commands, then transmits the no-ACK round commit
three times. No acknowledged broadcast address is used.

## RF message format

Every payload is exactly four bytes:

| Byte | Field | Meaning |
| ---: | --- | --- |
| 0 | `version` | Protocol version, currently `1` |
| 1 | `round` | Current eight-bit round identifier |
| 2 | `device` | Buzzer ID in `1..254`, or `255` for round commit only |
| 3 | `command` | One of the commands below |

| Value | Command | Direction |
| ---: | --- | --- |
| 1 | `ButtonPressed` | Buzzer to master |
| 2 | `LightOn` | Master to winning buzzer |
| 3 | `LightOff` | Master to buzzer during reset |
| 4 | `ArmRound` | Master unicast prepares a buzzer; no-ACK broadcast commits the prepared round |

Both sides reject unsupported versions, unknown commands, wrong device IDs,
and stale round IDs before changing state. After initial synchronization, a
buzzer uses modulo-256 half-range ordering: its current round and up to 127
newer values are accepted for preparation, while the older half is rejected.
This permits recovery after missed reset traffic without accepting the
immediately previous round. A broadcast commit is accepted only when its round
exactly matches a prior addressed preparation.

## Round and reset behavior

The master uses the explicit states `Resetting`, `Armed`, and `Locked`.

1. A debounced reset press moves the master to `Resetting` before any radio or
   audio work occurs.
2. Audio is paused when available, and `LightOff` is sent to every configured
   buzzer with at most three application attempts per device.
3. The master drains and flushes its RX FIFO, increments the round identifier,
   and waits for the reset button to be stably released.
4. The master attempts an addressed `ArmRound` for every configured buzzer.
   A buzzer that receives it enters `Prepared`, where button events remain
   disabled; missing acknowledgements are reported explicitly.
5. The master verifies the EEPROM journal, then attempts three no-ACK broadcast
   commits. A prepared buzzer with the exact round enters `Armed`; after at
   least one locally successful transmission, the master flushes RX and enters
   its own `Armed` state. The 30 ms button debounce is longer than this short
   three-packet commit batch.
6. The first valid `ButtonPressed` for the exact current round changes the
   master to `Locked` before LED delivery or audio playback is attempted.
   Later packets cannot select a second winner.

Both buttons use edge-based, non-blocking 30 ms debounce. A held button emits
no repeated events. A buzzer that is held while `ArmRound` arrives requires a
stable release before another press can be sent. Reset also triggers only once
per physical press.

Before broadcasting a round commit, the master stores that round in a
two-slot EEPROM journal. Each six-byte record contains a marker, protocol
version, journal sequence, round, CRC-8, and inverted CRC-8. Writes use
`EEPROM.update()` field by field, invalidate the destination first, publish its
marker last, and are read back for verification. The previous slot therefore
remains valid if power is lost during a write. Persisting before the no-ACK
commit ensures that a restarted master advances past any round that might
already have reached a buzzer. The round byte and journal sequence both wrap
naturally after 256 increments. The journal owns EEPROM addresses `0..11` on
the master.

RX FIFO clearing and exact validation make queued packets from the previous
round harmless. Modular half-range comparison treats the next 127 round values
as newer and the previous 128 as stale. The required four-byte RF packet has no
cryptographic authentication or session nonce, so it does not protect against
deliberate forged traffic. In particular, modulo ordering cannot distinguish a
preparation 1–127 rounds ahead from one stored or forged 129–255 rounds old,
and the same counter value returns after 256 rounds. This is outside the stale
FIFO threat handled here: nRF24L01 FIFOs are volatile and only three packets
deep.

## Master wiring

| Arduino Nano | Connects to | Notes |
| --- | --- | --- |
| D2 (`SoftwareSerial` TX) | DFPlayer RX | Put the existing 1 kΩ series resistor in this line. |
| D3 (`SoftwareSerial` RX) | DFPlayer TX | Direct serial input to the Nano. |
| D5 | Reset touch button to GND | Uses `INPUT_PULLUP`; active low. |
| D9 | nRF24L01 CE | Kept from the original design. |
| D10 | nRF24L01 CSN | Kept from the original design. |
| D11 | nRF24L01 MOSI | Hardware SPI. |
| D12 | nRF24L01 MISO | Hardware SPI. |
| D13 | nRF24L01 SCK | Hardware SPI. |
| 3.3 V | nRF24L01 VCC | Use a stable regulated 3.3 V supply. |
| 5 V regulated | DFPlayer VCC | Do not connect 6 V directly to DFPlayer VCC. |
| GND | Both modules and controls | All devices need a common ground. |

![Legacy master circuit](Master-Circuit.jpg)

The legacy master drawing is retained for reference, but its 6 V rail must not
be connected directly to DFPlayer VCC. Supply the player with regulated 5 V
and power the Nano according to the board's own input-voltage requirements.
Connect the DFPlayer speaker or DAC output to the intended speaker, amplifier,
or audio jack:

| DFPlayer output | Connect to | Important |
| --- | --- | --- |
| `SPK1` and `SPK2` | A suitable small speaker | This is a bridged output; do not connect either speaker terminal to GND. |
| `DAC_L`/`DAC_R` and GND | A line-level or amplified input/audio jack | Do not use the DAC pins to drive a low-impedance speaker directly. |

## Buzzer wiring

| Arduino Nano | Connects to | Notes |
| --- | --- | --- |
| D4 | LED anode through a 220–1000 Ω resistor | LED cathode goes to GND; active high. |
| D5 | Buzzer touch button to GND | Uses `INPUT_PULLUP`; active low. |
| D9 | nRF24L01 CE | Kept from the original design. |
| D10 | nRF24L01 CSN | Kept from the original design. |
| D11 | nRF24L01 MOSI | Hardware SPI. |
| D12 | nRF24L01 MISO | Hardware SPI. |
| D13 | nRF24L01 SCK | Hardware SPI. |
| 3.3 V | nRF24L01 VCC | Use a stable regulated 3.3 V supply. |
| GND | Radio, button, and LED cathode | Common ground. |

![Legacy buzzer circuit](Buzzer-Circuit.jpg)

The legacy buzzer drawing omits the LED current-limiting resistor. Do not drive
a normal LED directly from D4 without the series resistor.

## Audio files

The master uses `playMp3Folder(buzzerId)` for deterministic track selection.
Put MP3 files in the card's `/MP3` directory and use four-digit names:

```text
/MP3/0001.mp3  -> buzzer ID 1
/MP3/0009.mp3  -> buzzer ID 9
/MP3/0254.mp3  -> buzzer ID 254
```

Use a microSD card and filesystem supported by the DFPlayer Mini. Insert the
card before power-up. If the module or card is missing, the master logs the
failure and continues running the radio system without sound. Card removal,
insertion, timeouts, and file errors are reported over Serial at 57600 baud.
After successful online detection, playback commands use no-ACK mode because
some compatible modules announce their card but do not return command ACK
frames; asynchronous card and playback events are still monitored.
Master startup includes a 1.5-second DFPlayer/SD warm-up before initialization
so a cold start from a standalone power source behaves like a USB reset after
the module is already powered.

## Diagnostics

### nRF24L01

- `RF24 initialization failed` usually means incorrect CE/CSN/SPI wiring, no
  common ground, or unstable power.
- Power every nRF24L01 from stable `3.3 V`, never from 5 V. Place a decoupling
  capacitor close to the module; `10–100 µF` is a common starting range.
- Repeated `Radio delivery failed` messages mean Auto-ACK was not received.
  Check the target buzzer ID, its unique address, channel settings, antenna
  distance, and power integrity.
- The master continues after an unconfirmed `ArmRound` preparation so one
  offline buzzer cannot block the whole game. It prints a per-device failure
  and a summary count. Because an ACK itself can be lost, "unconfirmed" does
  not necessarily mean that the preparation packet was missed.
- If no preparation is acknowledged, every commit transmission fails, or the
  crash-safe EEPROM journal cannot be verified, the master stays in
  `Resetting`. Fix the reported fault, then press and release reset to retry;
  it never advertises such a round as armed.
- A failed `LightOn` does not unlock the round. The winner remains selected and
  the delivery failure stays visible in Serial diagnostics.
- Round-commit broadcast has no delivery ACK by design and is sent three
  times. A buzzer that misses all copies remains safely `Prepared` and cannot
  submit a button event. A later sequential preparation advances it past the
  missed commit so it can recover on the next reset; verify this failure mode
  on the real radios.

### DFPlayer Mini

- `DFPlayer unavailable or SD card missing` is non-fatal; the game continues
  without audio.
- Check regulated 5 V, common ground, D2/D3 direction, the 1 kΩ resistor on
  the Nano TX to DFPlayer RX line, card insertion, and `/MP3/NNNN.mp3` naming.
- `file not found` or `file index out of range` indicates a missing or
  incorrectly named track.

## Continuous integration

`.github/workflows/arduino.yml` installs the pinned Arduino CLI, AVR core, and
libraries, then compiles master and buzzer in separate matrix jobs with the
local `libraries/NF24BK` directory. CI validates compilation only; it does not
claim that RF timing, Auto-ACK behavior, LEDs, buttons, or audio were tested on
physical hardware.

Recommended real-hardware checks include simultaneous button presses, a held
button across reset, reset while packets are arriving, disconnected or weakly
powered radios, failed downlink ACKs, SD-card removal/reinsertion, every audio
track mapping, and both Nano bootloader variants used by the actual boards.
