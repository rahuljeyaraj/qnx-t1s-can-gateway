<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Chassis node

Firmware for the chassis zone of a bench model: a Seeed Studio XIAO RP2350
with a Soldered 333020 CAN FD board (Microchip MCP2518FD controller) on a
CAN FD bus. The node

- reads a steering potentiometer and sends its angle as `HAND_WHEEL`, 50
  times a second;
- reads a speed knob (a rotary encoder with a push button) and sends the
  speed as `CHASSIS_SPEED`, 20 times a second;
- moves the front-axle servo to the angle that `WHEEL_CMD` asks for, and
  holds it where it is when `WHEEL_CMD` stops.

The steering loop runs through a computer on the bus. The node does not
turn the potentiometer into a servo angle itself. Another node reads
`HAND_WHEEL` and answers with `WHEEL_CMD`.

It is built on the Arduino-Pico core (Earle Philhower) with PlatformIO,
and uses Pierre Molinaro's
[ACAN2517FD](https://github.com/pierremolinaro/acan2517FD) library for the
CAN controller. The node's logic is in [src/chassis.c](src/chassis.c),
which includes only standard C headers, so the host tests (`make check`
at the top of the repository) build and test it. [src/main.cpp](src/main.cpp)
connects it to the pins and the CAN controller.

The frame identifiers are this project's own catalogue, not a standard.

## Parts

| Part | Notes |
|---|---|
| Seeed Studio XIAO RP2350 | powered over its USB-C socket |
| Soldered 333020 CAN FD board | MCP2518FD with a 40 MHz crystal and an ATA6561 transceiver. Needs 5 V |
| 10 kΩ potentiometer, 270° | the steering wheel |
| Rotary encoder with a push button | the speed knob. Four edges a detent |
| SG90-type servo | the front axle. Needs its own 5 V supply |

## Wiring

Every signal below is a XIAO pad. All grounds join in one point.

| XIAO pad | GPIO | Goes to |
|---|---|---|
| D0 | 26 | servo signal (orange or yellow wire) |
| D1 | 27, ADC1 | potentiometer wiper (middle pin) |
| D3 | 5 | 333020 nCS (silkscreen "SCN") |
| D4 | 6 | encoder contact A, common pin to GND |
| D5 | 7 | encoder contact B, common pin to GND |
| D6 | 0 | encoder push button, other side to GND |
| D7 | 1 | 333020 INT (the plain INT pin on K1) |
| D8 | 2 | 333020 SCK |
| D9 | 4 | 333020 SDO (silkscreen "SD0"). The controller's output |
| D10 | 3 | 333020 SDI. The controller's input |
| 5V | | 333020 5V (silkscreen "VCC") |
| 3V3 | | potentiometer end pin 1 |
| GND | | 333020 GND, potentiometer end pin 3, encoder common, servo GND, the common ground |

| 333020 | Goes to |
|---|---|
| K3 terminal 2 (CANH), 1 (CANL) | the CAN pair to the other nodes (check the board's markings) |

- **Supply.** The 333020 runs its transceiver from the 5V pin and makes
  3.3 V for the controller with its own regulator. It has no 3.3 V pin,
  and its logic pins work at 3.3 V, so they connect straight to the
  XIAO. The 5V pad is the USB supply, so power the node from a USB port
  that gives 5 V, and check that the pad stays at 4.5 V or more while the
  node runs, the transceiver's minimum supply.
- **Potentiometer.** Its two end pins go to 3V3 and GND. Only D0 to D2
  have an ADC on the RP2350, and D1 is the one used. Turning it from
  one end to the other is the whole 270°. Swap the two end pins if
  turning clockwise lowers the angle.
- **Encoder.** The node turns on the internal pull-ups, and the contacts
  close to GND. Buttons and switches go to GND with pull-ups, never to
  3V3 with pull-downs: the RP2350 (A2 stepping) can leave a pin with its
  pull-down on stuck near 2 V (erratum RP2350-E9). A module with its own
  "+" pin (KY-040 style) works with "+" left open. Swap contacts A and B
  if turning clockwise lowers the speed.
- **Servo.** Power it from a 5 V supply that can take its stall current,
  not from the XIAO, and join the grounds. The signal is 3.3 V. Only one
  servo is on this node, so only one moves at a time. Keep the axle off
  its end stops: the node moves the servo through 1200 to 1800
  microseconds, and no further.
- **CAN bus.** A twisted pair, plus a ground wire, between the boards.
  Close the 120 Ω jumper (JP1) on the boards at both ends of the bus.
- **Status LED.** The XIAO's own LED shows the node's state. Steady means
  `WHEEL_CMD` arrives. Slow blink means the servo holds. Fast blink means
  the CAN controller is not running.
- **D2 and the back pads are not used.**

## Build

PlatformIO 6.1.19 is the release the project builds with.

```sh
pip install platformio==6.1.19
pio run -d nodes/chassis
```

The first build downloads the Arduino-Pico core, its toolchain and
ACAN2517FD. `platformio.ini` pins the platform to one commit and the
library to a release. On Windows, turn on long paths first (see the
[platform's README](https://github.com/maxgerhardt/platform-raspberrypi)).

## Flash

Plug the XIAO into a USB port and run

```sh
pio run -d nodes/chassis -t upload --upload-port COM16
```

Use the port name of your system. The core restarts a running sketch
into the boot loader by itself (it opens the port at 1200 baud). If the
board does not restart, or has no sketch yet, hold its BOOT button while
you plug it in. A drive appears. Copy
`nodes/chassis/.pio/build/xiao_rp2350/firmware.uf2` to it.

## Serial port

The log goes to the USB serial port. Open it at any baud rate with any
terminal, for example `pio device monitor -d nodes/chassis`. When a
terminal opens the port, the node says what it is, whether the CAN board
answers, and the commands. Once a second it prints one status line, for
example

```
up 4 s, 986 loops/s, can absent, tx 0 dropped 282, rx cmd 0 repeat 0 short 0 other 0, knob -91.5 deg (raw 462), speed 0.0 (count 0), wheel 0.0 applied 0.0 (holding), log dropped 0
```

and a line each time something changes: `WHEEL_CMD` starts or stops, the
potentiometer reading becomes valid or not, the knob is pushed, the
gateway's `GW_STATUS` changes, or the CAN controller changes state.

The log never holds up the node. A line goes out only if the USB port has
room for all of it, and `log dropped` counts the lines that did not.

## Self-test

The node starts without the CAN board and keeps working. If the controller
does not answer on SPI, it says "board absent" and tries again every
second, while it goes on reading its inputs and moving the servo. So the
wiring can be checked before the bus is connected.

Send these letters to the serial port.

| Key | Does |
|---|---|
| `t` | starts the self-test |
| `q` | leaves it. The servo holds where it is |
| `s` | prints the status line now |
| `h` | prints the banner and the commands |

In the self-test the servo sweeps from -30° to +30° and back every six
seconds, at the speed it normally moves, and `WHEEL_CMD` is ignored.
Every quarter of a second it prints one line

```
selftest: pot raw 2048 angle 0.0 valid | encoder A 1 B 1 push 0 count 0 speed 0.0 | servo -10.0 deg 1400 us | can absent
```

and the check is

- **pot raw** runs from near 0 to near 4095 as the wheel turns from one
  end to the other. Stuck at 0 or 4095 means the wiper wire is open or
  short, and the line says `INVALID`.
- **encoder A and B** are 1 at rest and change as the knob turns. **push**
  is 1 while the knob is pushed.
- **count** goes up by one for each detent clockwise and down for each
  detent the other way. **speed** follows it in steps of 2 km/h between 0
  and 120, and the push sets it to 0.
- **servo** sweeps. The horn moves smoothly and does not hit a stop.
- **can** says `up` once the 333020 answers.

## CAN FD settings

| Setting | Value |
|---|---|
| Nominal bit rate | 500 kbit/s, 80 time quanta, sample point 80 % |
| Data bit rate | 2 Mbit/s, 20 time quanta, sample point 80 % |
| Clock | 40 MHz crystal, no PLL, prescaler 1 |
| Nominal segments | propagation 31, phase 1 32, phase 2 16, SJW 16 |
| Data segments | propagation 7, phase 1 8, phase 2 4, SJW 4 |
| Transmitter delay compensation | automatic, offset 15 |
| CRC | ISO CAN FD |

`src/main.cpp` sets these segments explicitly (ACAN2517FD takes the
propagation segment and phase 1 together). Every node on the bus must use
the same bit timing, because the driver's own sample points did not read
this node's frames. The Pi's set-up is
[config/can-setup.sh.example](../../config/can-setup.sh.example). The node
prints its bit rates and sample points when the controller starts.

A frame that no node acknowledges is given up after three attempts, and
only a few frames wait in the driver, so the bus never gets a burst of old
values when it comes back.

## Frames

All identifiers are 11 bits. Multi-byte values are big-endian. A counter
is a byte that goes up by one for each frame and wraps from 255 to 0.

| Frame | Identifier | Direction | Format | Length | Bytes |
|---|---|---|---|---|---|
| `HAND_WHEEL` | 0x320 | out, 50 Hz | classic | 4 | 0-1 knob angle, int16 in 0.1°, -1350 to 1350. 2 flags, bit 0 = the potentiometer reading is valid. 3 counter |
| `CHASSIS_SPEED` | 0x330 | out, 20 Hz | CAN FD, bit rate switching | 16 | 0-1 speed, uint16 in 0.1 km/h, 0 to 1200. 2-3 encoder count, int16. 4 counter. 5-7 zero. 8-9 applied wheel angle, int16 in 0.1°. 10-15 zero |
| `WHEEL_CMD` | 0x240 | in | classic | 4 | 0-1 wheel angle, int16 in 0.1°, -300 to 300. 2 zero. 3 counter |
| `GW_STATUS` | 0x7F0 | in | classic | 2 | 0 bit 0 CAN bus up, bit 1 T1S bus up. 1 counter |

- The node reads classic and CAN FD frames alike and accepts frames longer
  than the length above. Shorter ones are dropped and counted.
- **Knob angle.** The 12-bit reading is filtered (a median of three, then
  a low-pass of 1/4) and mapped to -135.0° to +135.0°. A reading on a rail
  (0 or 4095) is not valid. `HAND_WHEEL` then keeps the last good angle
  and clears the flag.
- **Speed.** 2 km/h a detent, between 0 and 120 km/h. The push button sets
  it to 0. The encoder count is the detents turned since the node started
  and wraps at 16 bits. It does not stop at the speed's limits.
- **Applied wheel angle.** Where the servo is now, not where it was asked
  to go.
- **`GW_STATUS`** is only logged. It does not move the servo.

## Servo and steering safety

- At power-up the servo holds the centre, 1500 microseconds, until the
  first `WHEEL_CMD`.
- The pulse width is 1500 microseconds plus 10 microseconds for each
  degree of wheel angle. A `WHEEL_CMD` outside -30° to +30° is held at the
  end. `servo_us_per_deg` and `servo_invert` in `chassis_conf_init()` fit
  another servo or its direction.
- The servo moves at most 90° a second, however far the angle jumps.
- After 300 ms without a new `WHEEL_CMD` the servo stops where it is and
  holds that angle. There is no backup path. A frame whose counter did not
  go up is a repeat, and does not count as new, so a sender that has gone
  cannot keep the servo live by repeating its last frame. A new frame
  with a new counter resumes at once.
- A watchdog resets the node if its loop stops for two seconds. The servo
  then returns to the centre.

## Host tests

```sh
make check
```

at the top of the repository runs the node's logic under the address and
undefined-behaviour sanitizers, with no Arduino core and no hardware.

## Not checked yet

- The node on a CAN bus with a 333020 attached. The firmware has been run
  on a XIAO RP2350 with no CAN board, and its bit timing is the one an
  earlier chassis node firmware used on the bus.
- The potentiometer, encoder and servo are not wired yet. The pulses per
  degree, the four edges a detent and the LED polarity are assumptions.
- The 333020's SPI clock is 16 MHz (two fifths of the 40 MHz clock). Long
  jumper wires may need a shorter run.
- The XIAO's chip stepping (RP2350-E9). Wiring every input to GND with a
  pull-up makes it not matter.
