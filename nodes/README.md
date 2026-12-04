<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Node firmware

Firmware for the small nodes that talk to the gateway, one directory per
node. Each directory with a `platformio.ini` is a
[PlatformIO](https://platformio.org/) project, and CI builds every one of
them.

| Node | Bus | Board | Framework |
|---|---|---|---|
| [body](body/README.md) | 10BASE-T1S, PLCA coordinator | Seeed XIAO ESP32S3 + MikroElektronika Two-Wire ETH Click (MIKROE-5543) | ESP-IDF |
| [chassis](chassis/README.md) | CAN FD | Seeed XIAO RP2350 + Soldered 333020 (MCP2518FD) | Arduino-Pico |

The nodes share code with the gateway by path, never by copy. The body
node builds the gateway's IEEE 1722 codec, [src/acf.c](../src/acf.c),
from `src/`. Each node keeps its logic in portable C99 files with no
ESP-IDF or Arduino header, so the host tests in [tests/](../tests) check it with
`make check`, like the gateway's own code.

## Building

Install PlatformIO Core (built with 6.1.19, see
[.github/requirements-platformio.txt](../.github/requirements-platformio.txt)),
then from the repository's top directory:

```sh
pio run -d nodes/body                          # build
pio run -d nodes/body -t menuconfig            # change the settings
pio run -d nodes/body -t upload --upload-port <port>
pio device monitor -d nodes/body               # the console
```

The first build downloads the platform each `platformio.ini` pins and the
components each `src/idf_component.yml` names. `dependencies.lock` holds
their exact versions and hashes. Build output, the downloaded components
and the generated `sdkconfig.*` stay out of git.

ESP-IDF refuses a project path that contains a space. On Windows, if the
clone sits under such a path, map it to a drive letter first, for example
`subst Q: "C:\path with space\qnx-t1s-can-gateway"`, and build from
`Q:\nodes\body`.
