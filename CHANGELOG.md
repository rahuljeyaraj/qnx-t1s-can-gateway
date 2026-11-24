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

[unreleased]: https://github.com/rahuljeyaraj/qnx-t1s-can-gateway/commits/main
