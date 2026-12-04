<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Body node

The body node sits on the 10BASE-T1S bus as its PLCA coordinator
(node ID 0, node count 3). It shows the cabin light on a 16-pixel WS2812
ring and the hazard lights on two 8-pixel rings, moves a vent flap with a
hobby servo, and turns a speed needle with a NEMA 17 stepper behind an
A4988 driver. It takes its orders from `LIGHT_CMD`, `VENT_CMD` and
`CHASSIS_SPEED`, and reports what it shows in `BODY_STATUS`.

It runs on a Seeed XIAO ESP32S3 with a MikroElektronika Two-Wire ETH
Click (LAN8651). It uses Espressif's
[`espressif/lan865x`](https://components.espressif.com/components/espressif/lan865x)
component 0.2.0 for the MAC-PHY,
[`espressif/led_strip`](https://components.espressif.com/components/espressif/led_strip)
3.1.1 for the pixels (both Apache-2.0), and ESP-IDF's L2 TAP interface
for the raw IEEE 1722 frames (EtherType 0x22F0). It has a static IPv4
address too, so it answers ping.

Without a Click the node logs `Click absent` and keeps its outputs, its
console and its self-test running, so the wiring can be checked first.

| File | What it is |
|---|---|
| `src/body.c`, `src/body.h` | the frames: what the node takes from each, and `BODY_STATUS` (portable C99) |
| `src/body_out.c`, `src/body_out.h` | the arithmetic of the outputs: pixel colours and current limit, needle position and speed profile, vent angle (portable C99) |
| `src/body_eth.c`, `src/body_eth.h` | the Ethernet frames around the codec's packets (portable C99) |
| `src/main.c` | the shared state, the `net` and `status` tasks, start-up |
| `src/net.c` | the MAC-PHY on SPI, PLCA, the network interface, L2 TAP |
| `src/light.c`, `src/needle.c`, `src/vent.c` | the `light`, `needle` and `vent` tasks |
| `src/console.c` | the USB console and the self-test |
| `src/Kconfig.projbuild` | the settings |

## Wiring

Solder nothing while any supply is on. Wire GND first.

| XIAO pad | GPIO | Goes to |
|---|---|---|
| D8 | 7 | Click SCK |
| D9 | 8 | Click SDO (MISO) |
| D10 | 9 | Click SDI (MOSI) |
| D3 | 4 | Click CS |
| D1 | 2 | Click INT |
| D0 | 1 | Click RST |
| D2 | 3 | WS2812 DIN of the dome ring. Dome DOUT to the left hazard ring's DIN, its DOUT to the right ring's DIN |
| D4 | 5 | vent servo signal |
| MTCK (back pad) | 39 | A4988 STEP |
| MTDO (back pad) | 40 | A4988 DIR |
| MTDI (back pad) | 41 | A4988 EN |
| 3V3 | | Click 3V3, A4988 VDD |
| GND | | the common ground (below) |

On the board itself, the BOOT button (GPIO0) starts the self-test and
the user LED (GPIO21) shows the status.

Free pads are D5, D7 and MTMS (GPIO42). D6 (GPIO43) is UART0 TX, where
the chip's ROM prints its boot log at every reset, so nothing that moves
or lights goes there. D2 is a strapping pin. The pixel chain's data line
is low at reset, which is what the chip wants there.

### Power and ground

| Supply | Feeds | Notes |
|---|---|---|
| USB-C | the XIAO, and through its 3V3 pin the Click and the A4988 logic | |
| 5 V, 2 A or more | the 32 pixels and the vent servo | 470 to 1000 µF across it, close to the first ring. Never join it to the XIAO's 5V pin while the XIAO is on USB |
| 12 V | A4988 VMOT | 47 to 100 µF across VMOT and GND, close to the driver |

One common GND joins the XIAO, the Click, both A4988 GND pins, the servo,
all three rings, the 5 V supply and the 12 V supply. Signals have no
reference without it.

- **Pixels.** The data comes at 3.3 V, below the WS2812's threshold at
  5 V. It usually works with a short data wire (under about 20 cm), a
  GND wire next to it, and the dome ring close to the XIAO. The firmware
  keeps the chain's estimated current within 200 mA.
- **A4988.** MS1, MS2 and MS3 to VDD for 1/16 step. RST bridged to SLP.
  Set the current limit to 0.3 to 0.4 A per phase before the motor goes
  on: `VREF = 8 × Rs × I`, with Rs read off the sense resistors next to
  the chip. **Never connect or disconnect the motor while the driver has
  power.**
- **Servo.** 5 V from the separate supply, never from the 3V3 pin.

### The needle and its stop

The dial needs a printed stop at 0 km/h. At start-up, and on the
`home` command, the node turns the needle back by 270° at a slow speed,
so it ends against the stop wherever it started, and calls that 0. The
motor slips against the stop for the rest of the turn, which is why the
current limit stays low. 0 to 120 km/h is 0 to 240° of needle travel.
With homing turned off in the settings, the needle must sit at 0 when
the node starts.

Between moves the node turns the driver off after one second. The
driver keeps its step position, so the needle comes back to it.

### Chip select

The MAC-PHY needs a set-up time from chip select going low to the first
clock edge. On the Two-Wire ETH Click, transistor Q1, which drives the
chip select LED, slows the chip select edge down, and the component's
README says ESP32 boards need Q1 removed. By default the node drives
chip select as a GPIO and waits a set-up time before each transfer, so
the edge has settled before the clock starts. On a Click with Q1
removed, the setting "Chip select: SPI controller" lets the controller
drive it instead.

## Building and flashing

From the repository's top directory (see [../README.md](../README.md)
for PlatformIO):

```sh
pio run -d nodes/body
pio run -d nodes/body -t upload --upload-port <port>
pio device monitor -d nodes/body
```

The console is the XIAO's USB port. The log goes there, and the node
reads commands from it. With no program reading the port the node runs
on and drops its log.

## The console and the self-test

Type a command and Enter.

| Command | Does |
|---|---|
| `help` | lists the commands |
| `status` | the bus state, the light, vent and needle, and the counters |
| `test` | the whole self-test (below) |
| `test led`, `test px`, `test vent`, `test needle` | one part of it |
| `light R G B BRIGHT` | a cabin light, 0 to 255 and 0 to 100 |
| `hazard 0` or `hazard 1` | the hazard rings off or on |
| `vent PCT` | the vent, 0 to 100 |
| `speed KMH` | the needle, 0 to 120 |
| `home` | homes the needle again |

`light`, `hazard`, `vent` and `speed` build the same frames the bus
carries, so the next frame from the bus replaces them.

The self-test also starts from the BOOT button, pressed after start-up.
It walks every output and logs what should be seen.

1. The user LED blinks three times.
2. All 32 pixels red, green, blue, then white, one second each.
3. One pixel at a time, from 0 to 31. Pixels 0 to 15 are the dome, 16
   to 23 the left ring and 24 to 31 the right ring.
4. The dome white, then each hazard ring amber.
5. The vent shut, open, shut.
6. The needle at 0, 120, 60 and 0 km/h.

At the end the outputs follow the frames again. The status LED blinks
fast while the self-test runs. Otherwise it is steady with the T1S link
up and blinks once a second without it.

## Frames

The frames are this project's own demo catalogue, not a standard. They
are carried as ACF CAN Brief messages in raw Ethernet frames with
EtherType 0x22F0, sent to the gateway's multicast address
`91:e0:f0:00:01:00` with `can_bus_id` 1
([docs/wire-format.md](../../docs/wire-format.md)). Multi-byte fields are
big-endian. Counters go up by one per frame and wrap from 255 to 0.

| Frame | ID | Direction | Length | Bytes |
|---|---|---|---|---|
| `BODY_STATUS` | 0x130 | sent, every 200 ms | 8 | R, G, B and brightness of the dome as last commanded, hazard (0 or 1), vent shown (0 to 100 %), speed shown by the needle (0 to 120 km/h), counter |
| `LIGHT_CMD` | 0x230 | received | 6 | R, G, B (0 to 255), brightness (0 to 100), hazard (0 or 1), counter |
| `VENT_CMD` | 0x232 | received | 2 | vent (0 to 100 %), counter |
| `CHASSIS_SPEED` | 0x330 | received, routed from CAN FD by the gateway | 16 | bytes 0 and 1 the speed in 0.1 km/h (0 to 1200); the rest is not used here |
| `GW_STATUS` | 0x7F0 | received | 2 | the gateway's status frame ([docs/usage.md](../../docs/usage.md)); counted and shown by `status` |

- **The light.** The dome shows R, G and B scaled by the brightness. The
  hazard rings are amber while hazard is 1 and dark while it is 0; the
  sender paces any flashing by toggling it. The rings do not follow the
  brightness.
- **The vent** moves at 90° a second at most.
- **The needle** follows the speed with a smooth start and stop. A speed
  above 120 km/h puts it at 120.
- **When frames stop.** With no `LIGHT_CMD` for 1 s the node keeps the
  last colour, brightness and hazard state. With no `CHASSIS_SPEED` for
  1 s the needle stays where it is. At power-up the light is off, the
  vent shut and the needle at 0.
- **`BODY_STATUS`** goes out from start-up, whether or not commands
  arrive. Its light bytes echo the last valid `LIGHT_CMD`; the current
  limit can make the pixels dimmer than that.
- **Malformed frames** are counted and ignored. That is a frame shorter
  than its length above, a remote frame, a brightness above 100, a
  hazard above 1 or a vent above 100. Longer frames are accepted and the
  extra bytes ignored.

## Settings

`pio run -d nodes/body -t menuconfig`, menu "Body node". Times, speeds
and angles are starting points to tune on the bench.

| Setting | Default | Meaning |
|---|---|---|
| Pins | as in the wiring above | every pin; the status LED and the button can be off (-1) |
| SPI clock | 20 MHz | at most 25 MHz |
| Chip select | GPIO, 1 µs set-up time | or "SPI controller", for a Click with Q1 removed |
| MAC address | `02:00:00:00:00:02` | the MAC-PHY has none of its own; give every node its own |
| IPv4 address and netmask | `192.0.2.10`, `255.255.255.0` | static; there is no DHCP |
| PLCA node ID, node count | 0, 3 | 0 is the coordinator, 255 turns PLCA off |
| PLCA transmit opportunity timer | 32 bit times | the same on every node of the bus |
| Destination MAC address, `can_bus_id` | `91:e0:f0:00:01:00`, 1 | the gateway's `t1s_dst` and `bus_id` |
| Pixel current limit | 200 mA | at 20 mA per pixel and colour at full |
| Needle | 3200 steps a turn, 240° to 120 km/h, home 270° | 40 steps per 10 ms at most, speed change 2 a tick, homing at 10 |
| Needle driver off after | 1000 ms | 0 keeps it on |
| Vent | shut 45°, open 135°, 90° a second | servo pulse 500 µs at 0° to 2500 µs at 180° |
| Timeouts | 1000 ms | `LIGHT_CMD`, `CHASSIS_SPEED`, `GW_STATUS` |
| Status period | 200 ms | `BODY_STATUS` |
| Counter log | 10 s | 0 turns it off |

## Testing

`make check` runs `tests/test_body.c` on the build machine. It covers
each frame and its checks, `BODY_STATUS` timing and layout, a clock that
wraps, the pixel colours and current limit, the needle's position and
speed profile, the vent's angle and rate, and Ethernet frames to and
from the gateway's codec, among them the example packet of
[docs/wire-format.md](../../docs/wire-format.md).

## Known limitations

- Flashed on a XIAO ESP32S3 with nothing wired to it. It starts,
  reports the Click absent and runs the console and the self-test. It
  has not run with a Click, pixels, a servo or a stepper yet.
- The light bytes of `BODY_STATUS` echo the command, not a reading of
  the pixels.
- The needle has no sensor. If it slips during a move, it is off until
  the next homing.
- The frames carry no end-to-end protection. The counters are demo
  signals, not a safety function.
