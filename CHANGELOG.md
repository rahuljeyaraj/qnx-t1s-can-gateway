<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Build system for the `t1s-gateway` program and the `gw-inject` test
  tool.
- Host unit tests, run in CI.
- IEEE 1722 encoder and decoder for CAN and CAN FD frames: NTSCF
  packets with ACF CAN Brief messages, over Ethernet or UDP. ACF CAN
  messages are accepted on receive.
- Configuration file with a static routing table. Each route matches
  CAN identifiers by value and mask and can change the identifier, the
  CAN FD format and one payload byte, keep a minimum interval between
  frames, and send a fixed frame when its source goes quiet.
  `t1s-gateway -c` checks the file and reports the first error with its
  line number.
- `t1s-gateway` forwards frames between a SocketCAN interface and a
  10BASE-T1S interface by the routing table: raw Ethernet through BPF,
  or UDP, with each bus in its own io-sock instance if wanted, and a
  copy of chosen frames to a local UDP port. It logs to slog2, reads
  its file again on SIGHUP, logs its counters on SIGTERM, and opens a
  bus again when it comes back. `-n` prints the configuration as read,
  `-v` also logs to stderr, `-V` prints the version.
- `gw-inject`, a test tool that sends and receives IEEE 1722 ACF CAN
  messages over raw Ethernet or UDP.
- `t1s-gateway` checks each bus every `reopen` milliseconds, so it also
  finds an interface that was taken down, a 10BASE-T1S interface without
  carrier, or an io-sock instance that stopped while the bus was quiet.
- An example start script and `plms` configuration that run the
  gateway as a service, as a user without root, together with its two
  io-sock instances, each started again when it ends.

[unreleased]: https://github.com/rahuljeyaraj/qnx-t1s-can-gateway/commits/main
