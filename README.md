<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# qnx-t1s-can-gateway

A gateway between a CAN FD bus and a 10BASE-T1S Ethernet bus for QNX 8.0
on the Raspberry Pi 4 Model B. `t1s-gateway` is a QNX process that
forwards CAN and CAN FD frames between the two buses by a routing table
read from a text file:

- On the CAN side it uses SocketCAN, through QNX's SocketCAN module and
  a CAN driver from [qnx/socketcan](https://github.com/qnx/socketcan),
  such as `can-mcp25xxfd` for the Microchip MCP2518FD.
- On the 10BASE-T1S side it carries the frames as IEEE 1722 ACF CAN
  messages in NTSCF packets (EtherType 0x22F0), through the
  `devs-lan865x` driver from
  [qnx-t1s](https://github.com/rahuljeyaraj/qnx-t1s). The same packets
  can be sent over UDP instead. [docs/wire-format.md](docs/wire-format.md)
  describes the layout.

Each route matches CAN identifiers by value and mask and can change the
identifier, the CAN FD format and one payload byte, keep a minimum
interval between frames, and send a fixed frame when its source goes
quiet. The gateway sends a status frame to both buses, keeps each bus
working while the other is gone, opens a bus again when it comes back,
and runs under `plms` as a user without root.

Local processes can read frames from both buses and send frames to them
through the gateway's app channel, a QNX message-passing channel
attached by name: a process waits, blocked, until frames it wants
arrive, and the gateway keeps no state for it.

`gw-inject`, a test tool, sends and receives IEEE 1722 ACF CAN messages;
`gw-app`, another, is a client of the app channel.

## Status

0.1.0 is the first release. The codec, the configuration parser, the
routing table and the gateway core are tested on the build machine,
with a fake two-bus bench that plays the demo configuration. The whole
gateway has run on the Raspberry Pi 4 with a virtual CAN interface in
place of the CAN bus and the 10BASE-T1S board with no other node on the
bus; [docs/testing.md](docs/testing.md) lists those checks. It has not
run on a CAN board yet, nor with other nodes on either bus. The app
channel is tested on the build machine and built for the target, but
has not run on the target yet.

The versions follow [Semantic Versioning](https://semver.org/). What
they cover: the command line of `t1s-gateway`, the configuration file
format and keys, the packets it sends and accepts
([docs/wire-format.md](docs/wire-format.md)), the status frame, the
local feed, the app channel's messages (`src/gw_app_msg.h`), and the
supported SDP and board. `gw-inject` and `gw-app` are test tools and not
covered. Until 1.0 these may still change between minor
versions; [CHANGELOG.md](CHANGELOG.md) says what changed.

## Supported hardware

| Part | Supported |
|---|---|
| Board | Raspberry Pi 4 Model B |
| OS | QNX Software Development Platform (SDP) 8.0 with io-sock |
| CAN FD | Microchip MCP2518FD on SPI, with `can-mcp25xxfd` from qnx/socketcan |
| 10BASE-T1S | Microchip LAN8650/1 MAC-PHY on SPI, with `devs-lan865x` from qnx-t1s |

Tested with:

| Part | Tested with |
|---|---|
| OS | QNX SDP 8.0 and the QNX SDP 8.0 Quick Start Target Image for the Raspberry Pi 4 |
| Board | Raspberry Pi 4 Model B |
| CAN | QNX's SocketCAN module (`mods-can.so`, as supplied in qnx/socketcan) and its virtual CAN interface (`devs-can-vcan.so`); the gateway built against the header at commit `6e86ea4`. A Soldered 333020 board (MCP2518FD) with `can-mcp25xxfd` at the same commit, set up as in [docs/usage.md](docs/usage.md) "A CAN board", exchanging CAN FD frames with the demo's chassis node; the gateway itself not yet run on it |
| 10BASE-T1S | MikroElektronika Two-Wire ETH Click (MIKROE-5543) on the Pi, with a development build of `devs-lan865x` from qnx-t1s; no other node on the bus |
| Captures | Wireshark 4.6 |
| Host tests | gcc, plain and with the address and undefined-behaviour sanitizers |

Results are pass or fail, as described in
[docs/testing.md](docs/testing.md).

## Quick start

Build the gateway as in [docs/build.md](docs/build.md) and copy
`t1s-gateway` and [config/demo.conf.example](config/demo.conf.example)
to the Pi. Start the two io-sock instances, `/can` with the CAN driver
and `/alt` with the 10BASE-T1S driver, as root, and let the gateway's
user use the BPF device:
[docs/testing.md](docs/testing.md#set-up) shows each command, with a
virtual CAN interface if there is no CAN board. Then, as that user:

```sh
cp demo.conf.example gateway.conf     # set "can vcan0" for the virtual interface
./t1s-gateway -n -c gateway.conf      # check the file and print it as read
./t1s-gateway -v -c gateway.conf
```

The log shows both buses open and `down -> up`. A frame that a route
matches, sent on one bus, comes out on the other as the route says.
Stop the gateway with `kill <pid>`; it logs its counters and exits.

## Building

See [docs/build.md](docs/build.md). You need your own QNX SDP 8.0
installation and a checkout of
[qnx/socketcan](https://github.com/qnx/socketcan) for its header: this
repository contains no QNX files, and releases are source only.
`make check` runs the host tests, which need no SDP.

## Usage

[docs/usage.md](docs/usage.md) describes the command line, running on
the Raspberry Pi, running as a service under `plms` without root, the
configuration file, the status frame, the app channel, the layers and
demo configurations and the counters. The other documents:

- [docs/wire-format.md](docs/wire-format.md): the IEEE 1722 packets on
  10BASE-T1S and over UDP, and which frames are valid.
- [docs/architecture.md](docs/architecture.md): how the gateway is
  built and the path a frame takes.
- [docs/testing.md](docs/testing.md): the checks on the target with a
  virtual CAN interface, `gw-inject` and `gw-app`, each with what
  passes.

The CAN identifiers of the example configurations (0x120, 0x130, 0x220,
0x230, 0x232, 0x240, 0x320, 0x330 and 0x7F0) are this project's own
catalogue, not a standard.

## Known limitations

- The gateway has not run on a CAN board yet: the CAN side has been
  tested only with QNX's virtual CAN interface. The CAN port's handling
  of bus-off, restart and error passive has not run yet; the core's
  response to those states is tested on the build machine.
- On 10BASE-T1S it has run only with no other node on the bus. Frames
  from another node over raw Ethernet have not been received yet; the
  direction from 10BASE-T1S to CAN has been tested over UDP on the
  gateway's own machine.
- The body node firmware in [nodes/](nodes/README.md) has been built,
  its logic tested on the build machine, and it has run on its board
  with nothing wired to it. It has not run with a Click or on a bus
  yet.
- One CAN interface and one 10BASE-T1S interface per gateway process.
- The app channel serves processes on the same machine only: its
  messages are in the host's byte order. Only 11-bit identifiers can be
  read or sent through it, and a process that falls more than 64 frames
  behind loses frames (it is told how many).
- IEEE 1722-2016 NTSCF version 0 with ACF CAN Brief messages only (ACF
  CAN messages are accepted on receive, their timestamps ignored). No
  NTSCF version 1, no IEEE 1722-2025 message types, no time-synchronous
  formats, no timestamps and no gPTP.
- A remote frame's requested data length has no field in ACF CAN Brief,
  so it is lost on the way.
- No MAAP: the gateway sends to a fixed multicast address, set in the
  configuration.
- The BPF device needs root or an access list for the gateway's user,
  and io-sock creates it for root only each time its instance starts
  ([docs/usage.md](docs/usage.md#which-user-it-runs-as)).
- QNX's SocketCAN module and its CAN drivers are classed by QNX as
  Experimental, and the module is available only as the binary
  `mods-can.so` from qnx/socketcan.
- The Raspberry Pi 4 Model B is the only board it has run on.
- With PLCA off, the 10BASE-T1S driver reports carrier as long as the
  chip works, so a pulled cable is not seen as a bus that went away.
- After a reload with SIGHUP, the log shows `down -> up` for each bus,
  also for a bus whose settings did not change.
- The alive counters and the status frame are demo signals. The gateway
  does not protect frames end to end and makes no safety claims.

## Licence and provenance

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Every
file states its copyright and licence in SPDX form, checked with
[REUSE](https://reuse.software/). `.clang-format` is FreeBSD's
(BSD-2-Clause) and the Code of Conduct is the Contributor Covenant
(CC-BY-4.0).

The code is our own:

- The IEEE 1722 codec in `src/acf.c` is written from the field
  definitions of IEEE 1722-2016. Its test frames were computed field by
  field and cross-checked against bytes produced with the Open1722
  library (BSD-3-Clause, [COVESA/Open1722](https://github.com/COVESA/Open1722)
  at commit `714067b`); no Open1722 code is used.
- The CAN port is written against the header `hw/socketcan.h` from
  qnx/socketcan at commit `6e86ea4`. That header and `mods-can.so` come
  from QNX and are not in this repository: the build is pointed at your
  own checkout.
- The 10BASE-T1S port is written from FreeBSD's bpf(4) manual page.
- The test harness (`tests/t.h`, `tests/t.c`) is copied from the
  author's [qnx-t1s](https://github.com/rahuljeyaraj/qnx-t1s) driver,
  and the logging and signal handling follow it, under the same
  licence.

No code comes from GPL projects such as Linux `can-gw`, cannelloni or
Wireshark.

## Contributing

Bug reports, questions and patches are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Report security problems
privately as described in [SECURITY.md](SECURITY.md). Everyone taking
part follows the [Code of Conduct](CODE_OF_CONDUCT.md).
