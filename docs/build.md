<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Building

The gateway, `t1s-gateway`, and its test tools, `gw-inject` and
`gw-app`, are built with `qcc` from your own QNX Software Development Platform (SDP) 8.0
installation. This repository contains no SDP files.

## What you need

- QNX SDP 8.0 for aarch64le.
- A checkout of QNX's [socketcan](https://github.com/qnx/socketcan)
  project, for its header `hw/socketcan.h`. It is not part of the SDP
  and not included here. The gateway is built and tested with commit
  `6e86ea4`.
- A shell to run the SDP's environment script and `make`: Git Bash on
  Windows, or a shell on Linux.
- For the host tests only: gcc and GNU make on Linux, or in WSL on
  Windows. The host tests need no SDP.

Keep the SDP and the checkout in paths without spaces.

## Build the gateway

```sh
git clone https://github.com/qnx/socketcan.git <socketcan>
git -C <socketcan> checkout 6e86ea4
source <sdp>/qnxsdp-env.sh
make SOCKETCAN_INC=<socketcan>/lib/can/public
```

`qnxsdp-env.sh` sets `QNX_HOST` and `QNX_TARGET` and puts `qcc` and the
SDP's `make` on the `PATH`. `SOCKETCAN_INC` names the directory that
holds `hw/socketcan.h`. Without either, `make` stops and says what is
missing.

The results are `build/aarch64le/t1s-gateway`,
`build/aarch64le/gw-inject` and `build/aarch64le/gw-app`. Each carries its use message and version,
so on the target

```sh
use t1s-gateway
use -i t1s-gateway
```

print the options and the version. `make clean` removes `build/`.

## Run the host tests

The portable part of the gateway, everything except the QNX ports, is
plain C99 and is tested on the build machine, so the tests need no
hardware:

```sh
make check
```

On Windows, run it in WSL:

```sh
wsl make -C /mnt/c/<path>/qnx-t1s-can-gateway check
```

CI runs the same tests with sanitizers:

```sh
make check CC=gcc CFLAGS="-Wall -Wextra -Werror -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all"
```
