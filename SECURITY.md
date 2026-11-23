<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Security policy

## Reporting a vulnerability

Please do not report security problems in public issues, pull requests
or discussions.

Report them privately through GitHub:
[Report a vulnerability](https://github.com/rahuljeyaraj/qnx-t1s-can-gateway/security/advisories/new)
(Security tab, "Report a vulnerability").

Please include:

- the gateway version or commit,
- the QNX SDP version, BSP build, board, CAN and 10BASE-T1S hardware,
- what an attacker can do and how, with steps or a proof of concept,
- whether the problem is already known to anyone else.

## What happens next

- You get a first reply within 14 days.
- We agree on the facts, then work on a fix in a private fork.
- When the fix is released, a GitHub security advisory describes the
  problem, and the changelog lists it under Security. You are credited
  unless you prefer not to be.

## Supported versions

There is no release yet. Once there is, security fixes go into the
latest release only.

## Out of scope

Problems in QNX itself, QNX's SocketCAN module and CAN drivers, the
Raspberry Pi BSP or other software this project does not maintain belong
with their vendors; problems in the `devs-lan865x` driver belong with
[qnx-t1s](https://github.com/rahuljeyaraj/qnx-t1s). If such a problem
affects this gateway, you may still tell us, so we can add a workaround.
