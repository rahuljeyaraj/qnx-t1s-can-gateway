<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.1.0] - 2026-12-12

The first release.

### Added

- `t1s-gateway`, a QNX process that forwards CAN and CAN FD frames
  between a SocketCAN interface and a 10BASE-T1S interface by a static
  routing table. On 10BASE-T1S the frames travel as IEEE 1722 ACF CAN
  Brief messages in NTSCF packets, as raw Ethernet (EtherType 0x22F0)
  through BPF or over UDP port 17220; ACF CAN messages are accepted on
  receive. Each bus can run in its own io-sock instance.
- A configuration file with routes that match CAN identifiers by value
  and mask and can change the identifier, the CAN FD format and bit rate
  switching on CAN, and one payload byte by a table, keep a minimum
  interval between frames with the newest one sent, and send a fixed
  frame when their source goes quiet. Routes are one-way and the table
  is closed by default. `t1s-gateway -c` checks the file and reports the
  first error with its line number; `-n` prints the file as read.
- A gateway status frame (0x7F0) on every bus that is up, saying which
  buses are up, and a copy of chosen frames to a local UDP port.
- Recovery without help: a bus whose interface goes down, loses carrier
  or whose io-sock instance stops is closed, reported as down in the
  status frame, and opened again when it comes back, while the other
  bus keeps working. Each bus is also checked while it is quiet.
- Logging to slog2, the configuration read again on SIGHUP, and the
  counters per bus and per route logged on SIGTERM.
- `config/demo.conf.example`, the demo bench's routes;
  `config/plms.conf.example` and `config/start-gateway.sh.example`,
  which run the gateway under `plms` as a user without root together
  with its two io-sock instances.
- `config/can.conf.example` and `config/can-setup.sh.example`, which
  set up an MCP2518FD board: its io-sock configuration, and the bit
  timing that every node on the bus shares, set again after each start
  of the CAN instance once its interface is there. The driver's own
  timing did not read the chassis node's frames.
- `gw-inject`, a test tool that sends and receives IEEE 1722 ACF CAN
  messages over raw Ethernet or UDP.
- Host tests of the codec, the configuration parser, the routing table
  and the gateway core, with a fake two-bus bench that plays the demo
  (`make check`), and documents on building, usage, the wire format,
  the architecture and testing in `docs/`.
- `config/secpol.txt.example`, the rules for the gateway in a QNX security
  policy. With a policy in force, `config/can-setup.sh.example` lets the
  io-sock instance `/can` give up the rights of its start.

[unreleased]: https://github.com/rahuljeyaraj/qnx-t1s-can-gateway/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/rahuljeyaraj/qnx-t1s-can-gateway/releases/tag/v0.1.0
