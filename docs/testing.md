<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Testing

The host tests (`make check`, see [build.md](build.md)) cover the codec,
the configuration parser, the routing table and the gateway core. This
page describes the tests on the target with no CAN hardware and no
other 10BASE-T1S node: a virtual CAN interface (vcan) stands in for the
CAN bus, and `gw-inject` plays the 10BASE-T1S node. Results are pass or
fail.

## What you need

- A Raspberry Pi 4 Model B with QNX SDP 8.0, the 10BASE-T1S board, and
  `devs-lan865x.so` from [qnx-t1s](https://github.com/rahuljeyaraj/qnx-t1s)
  with its configuration file.
- From a build of [qnx/socketcan](https://github.com/qnx/socketcan):
  `mods-can.so`, `devs-can-vcan.so`, and the sample programs `can-write`
  and `can-read`.
- `t1s-gateway`, `gw-inject` and `gw-app` from this repository
  ([build.md](build.md)).
- `tcpdump`, and Wireshark on a PC to read its captures (optional).

## Set-up

As root, with full paths to the `.so` files:

```sh
io-sock -m mods-can.so -d devs-can-vcan.so -o prefix=/can
SOCK=/can ifconfig vcan0 create up
SOCK=/can ifconfig vcan0 mtu 72     # vcan starts with classic CAN only
io-sock -o prefix=/alt,config=lan865x.conf -d devs-lan865x.so
SOCK=/alt ifconfig lan865x0 inet 192.0.2.1/24 up
setfacl -m u:<user>:rw /alt/dev/bpf
```

Everything below runs as `<user>`, except `tcpdump`. Afterwards, stop
the two io-sock instances by their process IDs.

Two configuration files, both made from
[config/demo.conf.example](../config/demo.conf.example) with
`can vcan0`:

| File | Changes to the demo file |
|---|---|
| `l2.conf` | none besides `can vcan0`: raw Ethernet through `/alt/dev/bpf` |
| `udp.conf` | `t1s_mode udp`, `t1s_peer 127.0.0.1` and `t1s_sock /alt`, and no `t1s_bpf` |

With `udp.conf` the gateway also receives the datagrams it sends to
`127.0.0.1`. It recognises them by their `stream_id` and counts them as
`self` on the `t1s` bus.

A third file, `app.conf`, is
[config/layers.conf.example](../config/layers.conf.example) with
`can vcan0`, for the app channel.

## gw-inject

`gw-inject` sends one CAN frame in an IEEE 1722 packet, or listens and
prints each CAN frame it receives. `use gw-inject` lists every option.

```sh
gw-inject -S /alt -u 127.0.0.1 0x120 0207          # UDP to port 17220
gw-inject -b /alt/dev/bpf -f -s 0x120 0207         # raw Ethernet, CAN FD with BRS
gw-inject -l -b /alt/dev/bpf                       # print what goes over lan865x0
gw-inject -l -u 127.0.0.1 -p 17221                 # print the local feed
```

A printed frame looks like this: identifier, `[length]`, bytes, flags.
`(self)` marks a frame sent from this machine.

```
220 [2] 02 07 fd brs
```

Listening on the BPF device shows the frames sent from this machine as
well. The gateway does not see them: it reads only frames from other
nodes. So a frame sent with `gw-inject -b` on the gateway's own machine
does not reach the gateway; use UDP for that direction, or a second
node.

## Checks

### CAN to 10BASE-T1S, raw Ethernet

Start, in this order:

```sh
SOCK=/alt tcpdump -i lan865x0 -U -w gw.pcap ether proto 0x22f0   # root
gw-inject -l -b /alt/dev/bpf
t1s-gateway -v -c l2.conf
```

Then send the speed frame on vcan0:

```sh
SOCK=/can can-write -i 0x330 -d 11223344 vcan0
```

| Where | Pass |
|---|---|
| `gw-inject` | prints `330 [4] 11 22 33 44 (self)`, and `7f0 [2] 03 ..` status frames |
| Wireshark, on `gw.pcap` | IEEE 1722 NTSCF, ACF CAN Brief, `bus_id` 1, identifier 0x330, data `11223344`, from the interface's MAC address to `91:e0:f0:00:01:00` |

### 10BASE-T1S to CAN, UDP

```sh
SOCK=/can can-read --fd -f 0x220,0x7ff vcan0
t1s-gateway -v -c udp.conf
gw-inject -S /alt -u 127.0.0.1 0x120 0207
```

Pass: `can-read` shows a CAN FD frame with identifier 0x220, length 2
and the bytes `02 07`.

### The demo rules

With `udp.conf`, `can-read` as above, and the local feed printed by
`gw-inject -l -u 127.0.0.1 -p 17221`:

| Send | Pass |
|---|---|
| `gw-inject -S /alt -u 127.0.0.1 0x120 0207` | 0x220 `02 07` as CAN FD on vcan0 |
| the same with data `0508` | nothing: 5 is not in the map; route `stalk` counts `drop_map` |
| the same with `-k 2` | nothing: another `can_bus_id`; the 10BASE-T1S port counts `rx_other` |
| the same with `-n 5 -t 2` | the first frame goes out at once and only the newest of the others follows; route `stalk` counts `held` and `replaced` |
| nothing for longer than the route's `timeout` | 0x220 `00 00` (park) once on vcan0 |
| `SOCK=/can can-write -i 0x330 -d 0102 vcan0` | the local feed prints `330 [2] 01 02` |

### Signals

| Action | Pass |
|---|---|
| set `status_interval 0` in the file, then `kill -HUP` | the log shows the file read again, the counters, and the routes; status frames stop |
| add a line `bogus 1`, then `kill -HUP` | the log shows `<file>:<line>: unknown key 'bogus'` and that the configuration stays as it was; frames are still routed |
| `kill -TERM` | the counters in the log; exit status 0 |

### A bus that goes away

| Action | Pass |
|---|---|
| `SOCK=/can ifconfig vcan0 down` (root) | the log shows `can: vcan0: Network is down; closing` and `can: up -> down` |
| then `SOCK=/can ifconfig vcan0 up` | the log shows `can: vcan0: open` and `can: down -> up`; frames are routed again |
| the same with `status_interval 0` and no traffic | the same lines, within `reopen` milliseconds: the health check finds the interface down without a frame to send |
| `SOCK=/alt ifconfig lan865x0 down`, then `up` (root) | `t1s: lan865x0: Network is down; closing` and `t1s: up -> down`; after `up`, `t1s: lan865x0: open` and `t1s: down -> up` |

### The app channel

Start the gateway with `app.conf`, and in other shells:

```sh
t1s-gateway -v -c app.conf
gw-app -w can:0x320,can:0x330,t1s:0x130     # waits and prints
SOCK=/can can-read -f 0x240,0x7ff vcan0
gw-inject -l -b /alt/dev/bpf
```

| Action | Pass |
|---|---|
| the start | the log shows `app channel t1s-gateway: open`; `ls /dev/name/local` lists `t1s-gateway`; `gw-app -w` prints `bus_up 3` |
| `SOCK=/can can-write -i 0x320 -d fc180107 vcan0` | `gw-app -w` prints `can 320 [4] fc 18 01 07` |
| `SOCK=/can can-write -i 0x330 -d 0190001407 vcan0` | `gw-app -w` prints `can 330 [5] 01 90 00 14 07`; `gw-inject` prints `330 [5] 01 90 00 14 07 (self)`: route `speed` |
| `gw-app can 0x240 ff9c0007` | exit status 0; `can-read` shows 0x240 with `ff 9c 00 07` |
| `gw-app t1s 0x230 00ff0050000a` | exit status 0; `gw-inject` prints `230 [6] 00 ff 00 50 00 0a (self)` |
| `gw-app -f can 0x330 0190001407000000ff9c000000000000` | `can-read` shows a CAN FD frame of 16 bytes with bit rate switching |
| `gw-app can 0x240 010203040506070809` | `gw-app: ZW_GW_SEND: Invalid argument`: 9 bytes is no classic frame |
| `SOCK=/can ifconfig vcan0 down` (root) | `gw-app -w` prints `bus_up 2`; `gw-app can 0x240 01` prints `gw-app: ZW_GW_SEND: Network is down`; after `up`, `bus_up 3` |
| Ctrl-C on `gw-app -w` | it exits; at the gateway's exit the channel's `unblocked` counter is 1 |
| a second `t1s-gateway -c app.conf` | it logs `app channel t1s-gateway: name_attach: File exists` and exits with status 1; the first keeps running |
| `pidin -p <pid of t1s-gateway>` | two threads; thread 1 in `RECEIVE` while no client is served |
| `kill -TERM <pid of t1s-gateway>` | `gw-app -w` ends with an error; the log shows the counters, `ring: last …` and the channel's line; exit status 0 |

Stopping an io-sock instance and the gateway itself are checked with
the service set-up, where `plms` starts them again: see "Running as a
service" in [usage.md](usage.md#checks).
