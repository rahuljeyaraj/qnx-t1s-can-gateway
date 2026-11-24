<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Usage

`t1s-gateway` reads a configuration file that names the two interfaces
and lists the routes between them. A frame goes from one bus to another
only if a route says so.

```sh
t1s-gateway -c /path/to/gateway.conf
```

The program does not open the buses yet: it reads and checks the
configuration file, then exits. It exits with status 0 if the file is
good, and with status 1 after printing the first error:

```
t1s-gateway: gateway.conf:23: route stalk: brs 1 needs CAN FD frames, but fd is 0
```

Warnings are printed the same way, with `warning:` after the line
number, and do not stop the program.

## The configuration file

The file is plain text, one setting per line:

- `key value` sets a value. Words are separated by spaces or tabs.
- `#` starts a comment, which runs to the end of the line.
- `route <name>` starts a route block and `end` closes it. The keys of a
  route go between the two, one per line.
- Numbers are decimal (`500`) or hexadecimal with `0x` (`0x220`).
- Each key may be given once: once in the file, or once in each route.
- Lines are at most 255 characters long; the file is at most 64 KiB.

### Interface keys

| Key | Value | Default | Meaning |
|---|---|---|---|
| `can` | interface name | `can0` | The CAN interface. |
| `can_sock` | path, or `""` | `""` | The prefix of the io-sock instance that runs the CAN driver, such as `/can`. `""` means the default instance. |
| `t1s` | interface name | `lan865x0` | The 10BASE-T1S interface. |
| `t1s_mode` | `l2` or `udp` | `l2` | `l2` sends IEEE 1722 frames as raw Ethernet (EtherType 0x22F0) through BPF; `udp` sends the same packets over UDP port 17220. See [wire-format.md](wire-format.md). |
| `t1s_bpf` | path | `/dev/bpf` | `l2`: the BPF device of the io-sock instance that runs the 10BASE-T1S driver, such as `/alt/dev/bpf`. |
| `t1s_dst` | MAC address | `91:e0:f0:00:01:00` | `l2`: the destination address of the frames the gateway sends. |
| `t1s_peer` | IPv4 address | none | `udp`: where the datagrams go, one address or the broadcast address of the subnet. Required in `udp` mode. |
| `t1s_sock` | path, or `""` | `""` | `udp`: the prefix of the io-sock instance of the 10BASE-T1S interface. |
| `bus_id` | 0 to 31 | `1` | The `can_bus_id` the gateway writes into each ACF message. |
| `stream_index` | 0 to 65535 | `1` | The low 16 bits of the NTSCF `stream_id`; the upper 48 bits are the interface's MAC address. |
| `local_port` | 0 to 65535 | `0` | A UDP port on the loopback address that gets a copy of the frames routed to `local`, for a local display program. `0` turns it off. |
| `status_interval` | milliseconds | `0` | How often the gateway sends its status frame (below). `0` turns it off. |
| `reopen` | milliseconds, at least 1 | `1000` | How long to wait between tries to reopen a bus that went away. |
| `log` | `error`, `warn`, `info` or `debug` | `info` | The lowest level of message that is logged. |

Interface names are at most 15 characters long and paths at most 63.

### Route keys

A route takes frames from one bus and sends them to one or more others.
It is one-way: the other direction needs its own route.

| Key | Value | Meaning |
|---|---|---|
| `from` | `<bus> <id>[/<mask>] [eff]` | Required. The bus the frames come from, `can` or `t1s`, and which identifiers match: a frame matches if its identifier ANDed with the mask equals `id`. Without a mask, only `id` itself matches. `eff` matches 29-bit identifiers; without it, the route matches 11-bit identifiers only. |
| `to` | `<bus>...` | Required. Where the frames go: one or more of `can`, `t1s` and `local`. |
| `id` | identifier | Send the frames with this identifier instead of their own. |
| `fd` | `0` or `1` | For frames sent on `can` only: `1` sends them as CAN FD frames, `0` as classic CAN frames. Without it, each frame keeps its format. |
| `brs` | `0` or `1` | For CAN FD frames sent on `can` only: set or clear bit rate switching. |
| `map` | `<byte> <from>:<to>...` | Replace the value of payload byte `<byte>` (0 is the first) by the table, up to 8 pairs. A frame whose byte is not in the table, or that is too short to have the byte, is dropped. |
| `min_interval` | milliseconds | Send at most one frame per interval. A frame that arrives too early is held, and a newer one replaces it, so when the interval ends the newest value goes out ("last is best"). `0`, the default, sends every frame at once. |
| `timeout` | `<ms> [<byte>...]` | If no frame has matched the route for this long, send a fixed frame once to every destination, with the bytes given (two hex digits each, such as `00 0a`). The frame has the route's `id`, or the matched identifier if the route matches only one. It is sent again only after frames have come and gone quiet again. The time counts from start-up, so a source that never sends also gets its timeout frame. |

### How a frame is routed

1. **Match.** A frame from bus *B* is taken, for each destination bus,
   by the first route in the file that comes from *B*, matches the
   frame's identifier and sends to that destination. So routes listed
   earlier win, and one frame can feed several routes that send to
   different buses. A frame no route takes is dropped and counted as
   `unrouted`.
2. **Change.** The route's `id` and `map` apply to every destination;
   `fd` and `brs` apply only to the copy sent on `can`. A CAN FD frame
   longer than 8 bytes cannot become a classic frame: it is dropped on
   that destination and counted (`drop_len`), never cut. CAN FD has no
   remote frames, so a remote frame on a route with `fd 1` is dropped in
   the same way.
3. **Rate.** `min_interval` holds frames back as described above.
4. **Send.** Each destination that is up gets the frame. A bus that is
   down gets nothing: the frame is dropped and counted (`drop_down`),
   and nothing is kept to send later, so a bus that comes back never
   receives old values. A failed send is counted (`drop_send`) and not
   retried.

Two rules keep frames from going round in circles:

- A route may send to the bus it comes from only if it changes the
  identifier, to one that no route matches on that bus. The file is
  refused otherwise.
- The gateway ignores its own frames when it sees them again on the
  shared 10BASE-T1S medium.

### Checks when the file is read

Besides the value of each key, the file is refused if:

- a route has no `from` or no `to`, or no `end`;
- two routes have the same name, or there are more than 32 routes;
- `fd` or `brs` is given for a route that does not send to `can`, or
  `brs 1` together with `fd 0`;
- a route's `id` does not fit an 11-bit identifier on an 11-bit route;
- `from` gives an identifier with bits outside its mask, so that it can
  never match;
- a route's `timeout` is not longer than its `min_interval`, or the
  timeout frame has no fixed identifier, or it is longer than 8 bytes on
  a route with `fd 0`; its length must be a CAN FD length (0 to 8, 12,
  16, 20, 24, 32, 48 or 64);
- a route sends back to its own bus without an identifier that no route
  there matches;
- `t1s_mode udp` is given without `t1s_peer`.

It warns, but goes on, if a route sends to `can` with `fd 0` (CAN FD
frames longer than 8 bytes will be dropped), and if the file has no
routes.

## The gateway status frame

With `status_interval` set, the gateway sends a status frame to every
bus that is up, so that the nodes can tell whether the gateway and the
other bus are there. It is a classic frame with the 11-bit identifier
0x7F0 and 2 bytes:

| Byte | Meaning |
|---|---|
| 0 | bit 0: the CAN bus is up; bit 1: the 10BASE-T1S bus is up |
| 1 | a counter, one more in each status frame, from 255 back to 0 |

A CAN bus in the error-passive state counts as up.

## The demo configuration

[config/demo.conf.example](../config/demo.conf.example) sets up the demo
bench: a cabin node on 10BASE-T1S with a wiper stalk, and a chassis node
on CAN FD with a wiper servo and a speed knob. The identifiers and
payloads are this project's own demo catalogue, not a standard:

| Frame | Identifier | From → to | Bytes |
|---|---|---|---|
| `CABIN_STALK` | 0x120 | cabin node → gateway (10BASE-T1S) | 2: stalk position (0 off, 1 interval, 2 low, 3 high), counter |
| `WIPER_CMD` | 0x220 | gateway → chassis node (CAN FD, with bit rate switching) and → cabin node | 2: wiper mode (0 park, 1 interval, 2 low, 3 high), counter |
| `CHASSIS_SPEED` | 0x330 | chassis node → gateway (CAN FD) → cabin node and local feed | 16: speed in 0.1 km/h (big-endian), knob reading, counter, then zeros |
| `GW_STATUS` | 0x7F0 | gateway → every bus | 2: see above |

Its two routes:

- **`stalk`** turns `CABIN_STALK` into `WIPER_CMD`. It sends the result
  to the chassis node as a CAN FD frame, and back to the cabin node, so
  that the cabin node shows the mode the gateway chose. The map passes
  the four stalk positions through and drops anything else. If the stalk
  goes quiet, the route sends `WIPER_CMD` with mode 0 (park) once.
- **`speed`** passes `CHASSIS_SPEED` to the cabin node and the local feed
  unchanged.

The times in the file are example settings, not recommendations.

## Counters

The gateway counts what happens to frames, per bus and per route. They
are logged as one line per bus and one per route:

```
bus can: up, rx 10, self 0, unrouted 1, tx 12, drop_down 0, drop_send 0
route stalk: in 9, out 18, held 2, replaced 1, drop_down 0, drop_len 0, drop_map 0, drop_send 0, timeouts 1
```

| Counter | Counts |
|---|---|
| bus `rx` | frames received on the bus |
| bus `self` | of those, the gateway's own frames seen again (ignored) |
| bus `unrouted` | of those, frames that no route takes |
| bus `tx` | frames sent on the bus, status frames included |
| bus `drop_down` | frames not sent because the bus was down |
| bus `drop_send` | frames not sent because sending failed |
| route `in` | frames the route took |
| route `out` | frames the route sent, once per destination |
| route `held` | frames held back by `min_interval` |
| route `replaced` | held frames replaced by a newer one before they went out |
| route `drop_down` | frames not sent because the destination was down |
| route `drop_len` | frames that do not fit the CAN format of the destination |
| route `drop_map` | frames dropped by the byte map |
| route `drop_send` | frames not sent because sending failed |
| route `timeouts` | times the timeout frame went out |
