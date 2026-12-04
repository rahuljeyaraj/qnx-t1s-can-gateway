<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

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
  of the CAN instance. The driver's own timing did not read the chassis
  node's frames.
- The app channel: with the key `app_channel`, local processes read
  frames from both buses and send frames to them through a QNX
  message-passing channel attached by that name (`ZW_GW_WAIT`,
  `ZW_GW_SEND`, in `src/gw_app_msg.h`). The gateway keeps the last 64
  frames the buses delivered, each with a sequence number, and answers
  a waiting process when frames it wants arrive or the buses go up or
  down, so a process never polls and the gateway keeps no state for it.
  The thread that serves the channel runs at the priority of its client.
- `config/layers.conf.example`, the configuration of the layered car
  bench: the app channel and one route, the speed from CAN to
  10BASE-T1S.
- `gw-app`, a test client of the app channel.
- `gw-inject`, a test tool that sends and receives IEEE 1722 ACF CAN
  messages over raw Ethernet or UDP.
- Host tests of the codec, the configuration parser, the routing table,
  the gateway core, the frame ring and the app channel's messages, with
  a fake two-bus bench that plays the demo and the layers configurations
  (`make check`), and documents on building, usage, the wire format,
  the architecture and testing in `docs/`.
- `nodes/chassis`, firmware for a chassis node on CAN FD: a Seeed Studio
  XIAO RP2350 with a Soldered 333020 board (Arduino-Pico, PlatformIO).
  It sends a steering potentiometer's angle and a speed knob's speed,
  moves a front-axle servo from the frames it receives, and holds the
  servo where it is when they stop. It runs without the CAN board and has
  a serial self-test for checking the wiring. CI builds it, and its logic
  has host tests.
- Firmware for a body node in `nodes/body` (ESP-IDF, Seeed XIAO ESP32S3
  with a Two-Wire ETH Click), the 10BASE-T1S bus's PLCA coordinator. It
  shows a cabin light and hazard lights on WS2812 rings from `LIGHT_CMD`
  (0x230), moves a vent flap from `VENT_CMD` (0x232) and a speed needle
  on a stepper from `CHASSIS_SPEED` (0x330), and reports them in
  `BODY_STATUS` (0x130). A USB console and a self-test drive every
  output without the bus. CI builds it; its logic is part of the host
  tests.

[unreleased]: https://github.com/rahuljeyaraj/qnx-t1s-can-gateway/commits/main
