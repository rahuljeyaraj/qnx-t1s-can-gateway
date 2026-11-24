<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# qnx-t1s-can-gateway

A gateway between a CAN FD bus and a 10BASE-T1S Ethernet bus for QNX 8.0
on the Raspberry Pi 4 Model B. `t1s-gateway` is a QNX process that
forwards CAN and CAN FD frames between the two buses by a routing table
read from a text file:

- On the CAN side it uses SocketCAN, through QNX's `can-mcp25xxfd`
  driver and SocketCAN module from
  [qnx/socketcan](https://github.com/qnx/socketcan).
- On the 10BASE-T1S side it carries the frames as IEEE 1722 ACF CAN
  messages in NTSCF packets (EtherType 0x22F0), through the
  `devs-lan865x` driver from
  [qnx-t1s](https://github.com/rahuljeyaraj/qnx-t1s). The same packets
  can be sent over UDP instead. [docs/wire-format.md](docs/wire-format.md)
  describes the layout.

The repository also holds two Zephyr applications for test nodes, one on
each bus, that use the same IEEE 1722 code as the gateway.

## Status

In development, not usable yet. Options, the configuration file format,
file names and the source layout will change without notice until the
first release.

## Planned supported hardware

| Part | Planned support |
|---|---|
| Board | Raspberry Pi 4 Model B |
| OS | QNX Software Development Platform (SDP) 8.0 with io-sock |
| CAN FD | Microchip MCP2518FD on SPI, with `can-mcp25xxfd` from qnx/socketcan |
| 10BASE-T1S | Microchip LAN8650/1 MAC-PHY on SPI, with `devs-lan865x` from qnx-t1s |
| Test nodes | ESP32-S3 boards with Zephyr |

Nothing in this table is tested yet. The table will list the SDP version,
BSP build and the qnx/socketcan and qnx-t1s versions each release was
tested with.

## Building

See [docs/build.md](docs/build.md). You need your own QNX SDP 8.0
installation and a checkout of
[qnx/socketcan](https://github.com/qnx/socketcan) for its header: this
repository contains no QNX files, and releases are source only.

## Usage

[docs/usage.md](docs/usage.md) describes the command line, running on
the Raspberry Pi, running as a service under `plms` without root, the
configuration file, the demo configuration and the counters. [docs/testing.md](docs/testing.md) shows how to test on
the target with a virtual CAN interface and the `gw-inject` tool.
[docs/architecture.md](docs/architecture.md) shows how the gateway is
built and the path a frame takes.

## Licence

Apache License 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE). Every
file states its copyright and licence in SPDX form, checked with
[REUSE](https://reuse.software/).

## Contributing

Bug reports, questions and patches are welcome. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Report security problems
privately as described in [SECURITY.md](SECURITY.md). Everyone taking
part follows the [Code of Conduct](CODE_OF_CONDUCT.md).
