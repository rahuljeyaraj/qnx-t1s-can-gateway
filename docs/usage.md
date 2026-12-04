<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Usage

`t1s-gateway` reads a configuration file that names the two interfaces
and lists the routes between them, opens both buses, and forwards
frames until it is stopped. A frame goes from one bus to another only
if a route says so.

```sh
t1s-gateway -c /path/to/gateway.conf
```

## Command line

| Option | Meaning |
|---|---|
| `-c file` | Read the configuration from `file`. Required. |
| `-n` | Check the file, print the configuration as the gateway read it, defaults included, in the file's own syntax, and exit. Opens nothing. |
| `-v` | Write every log message to stderr as well as to slog2. |
| `-V` | Print the version and exit. |

If the file cannot be read or has an error, the gateway prints the
first error and exits with status 1 before it opens anything:

```
t1s-gateway: gateway.conf:23: route stalk: brs 1 needs CAN FD frames, but fd is 0
```

Warnings are printed the same way, with `warning:` after the line
number, and do not stop the program.

### Signals

| Signal | Effect |
|---|---|
| SIGTERM, SIGINT | Log the counters, close the buses and exit with status 0. |
| SIGHUP | Read the file again. If it has no errors, log the counters and then use it: the routes and the counters start afresh, and a bus whose settings changed is closed and opened again. If it has an error, log the error and keep the configuration in use. |

### Log

Messages go to slog2, in the buffer set `t1s_gateway` (slog2 shows the
`-` of the program name as `_`):

```sh
slog2info -b t1s_gateway
```

Errors and warnings also go to stderr; with `-v`, every message does.
The `log` key sets the lowest level that is logged.

### When a bus goes away

The gateway never exits because of a bus. If a bus cannot be opened at
start-up, or a read or a write shows that its interface or its io-sock
instance has gone (for example after `ifconfig vcan0 down`), the gateway
logs it once, reports the bus as down, and tries to open it again every
`reopen` milliseconds. Frames for a bus that is down are counted and
dropped (`drop_down`), not kept for later; the other bus keeps working.

A quiet bus has no reads or writes that could fail, so every `reopen`
milliseconds the gateway also checks each open bus:

| Bus | Check | Fails when |
|---|---|---|
| CAN | `SIOCGCANDEVINFO` on the socket | the interface is down (`IFF_UP` clear), or the interface or its io-sock instance has gone |
| 10BASE-T1S, raw Ethernet | `BIOCGBLEN` on the BPF device; `SIOCGIFFLAGS` and `SIOCGIFMEDIA` on the interface | the instance has gone, the interface is down, or its driver reports no carrier |
| 10BASE-T1S, UDP | `getsockname()` on the socket; the same interface checks if `t1s` names one | the same |

The log names the cause:

| Log message | Cause |
|---|---|
| `can: vcan0: Network is down; closing` | the interface was taken down |
| `can: vcan0: Bad file descriptor; closing` | the io-sock instance has gone |
| `t1s: lan865x0: cannot open: Permission denied; trying every 1000 ms` | the BPF device is back, but not yet open to the gateway's user (see [Which user it runs as](#which-user-it-runs-as)) |
| `can: vcan0: cannot open: No such device or address; …` | the instance is there, but the interface is not (yet) |

The 10BASE-T1S driver from qnx-t1s reports carrier from the chip's
state: with PLCA off, carrier stays on as long as the chip works, also
with no cable on the bus.

## Running on the Raspberry Pi

Each bus runs in its own io-sock instance, so that either can stop
while the other keeps working:

| Instance | Holds | Started with |
|---|---|---|
| `/can` | QNX's SocketCAN module and a CAN driver: `can0` | `io-sock -m <dir>/mods-can.so -d <dir>/<CAN driver>.so -o prefix=/can` |
| `/alt` | the 10BASE-T1S driver from qnx-t1s: `lan865x0` | `io-sock -o prefix=/alt,config=<lan865x.conf> -d <dir>/devs-lan865x.so` |

The demo configuration uses these names. One instance with both drivers
works too: leave `can_sock` at `""` and set `t1s_bpf` to that
instance's BPF device.

As root:

1. Start both instances.
2. Bring up the 10BASE-T1S interface. An address is needed only for
   `t1s_mode udp`:
   ```sh
   SOCK=/alt ifconfig lan865x0 inet 192.0.2.1/24 up
   ```
3. Let the gateway's user read and write the BPF device. io-sock creates
   it for root only, each time the instance starts:
   ```sh
   setfacl -m u:<user>:rw /alt/dev/bpf
   ```
   [config/start-gateway.sh.example](../config/start-gateway.sh.example)
   does this step and starts the gateway as that user.

Then, as that user:

```sh
t1s-gateway -c gateway.conf
```

The CAN socket needs no root. Starting io-sock, `ifconfig` and
`setfacl` do.

| Check | Pass |
|---|---|
| `t1s-gateway -n -c gateway.conf` | prints the configuration; exit status 0 |
| `slog2info -b t1s_gateway` after the start | `can: can0: open` and `t1s: lan865x0: open`, then `can: down -> up` and `t1s: down -> up` |
| a frame that a route matches, sent on one bus | arrives on the other bus as the route says; the route's `out` counter goes up |
| `kill -TERM <pid of t1s-gateway>` | the counters in the log; exit status 0 |

[testing.md](testing.md) shows how to test with a virtual CAN
interface and no other 10BASE-T1S node.

### A CAN board

The CAN board is a Microchip MCP2518FD (the Soldered 333020, with a
40 MHz crystal) on SPI0 chip select 0, with its INT pin on GPIO25. It
runs under `can-mcp25xxfd` from qnx/socketcan. Three things set it up.

1. **The SPI device.** The chip needs SPI mode 0 with 8-bit words. The
   Pi's `spi.conf` sets bus 0 `dev0` differently, and the driver does not
   change it. Give `dev0` `cpha=0`, `cpol=0`, `word_width=8` and
   `bit_order=msb`, with a clock of 4 MHz to start, and start
   `spi-bcm2711` with that file. The 10BASE-T1S driver sets its own mode
   on `dev1`, so `dev1` stays as it is.
2. **The CAN instance.** Start io-sock with
   [config/can.conf.example](../config/can.conf.example):
   ```sh
   io-sock -m <dir>/mods-can.so -d <dir>/devs-can-mcp25xxfd.so -o prefix=/can,config=<dir>/can.conf
   ```
3. **The bit timing.** Run
   [config/can-setup.sh.example](../config/can-setup.sh.example) as root
   after every start of the instance. It sets the bit timing on `can0`
   and brings it up.

Every node on a CAN bus must use the same bit timing. Given only bit
rates, the driver picks its own sample points (87.5 % nominal, 75 %
data) and a small synchronisation jump width (SJW). With those, the Pi
did not read the frames of the demo's chassis node, while the chassis
node read the Pi's. The script sets the chassis node's timing on the
Pi: 500 kbit/s nominal and 2 Mbit/s data, both sampled at 80 %, with
the largest SJW each phase allows. With it, frames pass both ways. To
change the timing, change it in the script and on every node at once.

A new instance starts with the driver's own timing. So under `plms`,
the script is a task of `can_sock`, in place of the tasks `vcan` and
`mtu` of [config/plms.conf.example](../config/plms.conf.example):

```
component "can_sock" {
    task "main" {
        // QNX's SocketCAN module and the MCP2518FD driver, from
        // qnx/socketcan, with the board's configuration.
        command = "/system/bin/io-sock"
        args = "-m /data/t1s-gateway/mods-can.so -d /data/t1s-gateway/devs-can-mcp25xxfd.so -o prefix=/can,config=/data/t1s-gateway/can.conf"
        exec()
    }
    task "board" {
        // The bit timing that every node on the bus shares, then up.
        command = "/data/t1s-gateway/can-setup.sh"
        waitfor_pathname("/can/dev/socket", 100, 5000)
        exec_expect_exit(0, 5000)
    }
    task "recovery" {
        repair = "RESTART"
        max_tries = 5
        wait_time = 500
    }
    start_sequence = ["main", "board"]
}
```

`canctrl`, which the script runs, is built from qnx/socketcan along
with the driver. Copy it to the same directory. `plms` needs the
configuration file's path to be absolute.

| Check (root) | Pass |
|---|---|
| `can-setup.sh` | exit status 0; `SOCK=/can ifconfig can0` shows `UP,RUNNING` and `mtu 72` |
| `SOCK=/can canctrl can0 timing` and `dtiming` | `sample_point = 800`, with `sjw = 16` nominal and `sjw = 4` data |
| frames from another node | `SOCK=/can can-read --fd can0` prints them |
| `kill -9 <pid of the /can io-sock>` under `plms` | `plms` starts `/can` again, runs `board`, and frames arrive again |

## Running as a service

QNX's process launcher and monitor, `plms`, can run the gateway and both
io-sock instances, and start each again when it ends.
[config/plms.conf.example](../config/plms.conf.example) has one
component for each, in one module:

| Component | Runs | Then | When it ends |
|---|---|---|---|
| `can_sock` | io-sock `/can` with the SocketCAN module and a CAN driver | creates `vcan0` (for tests; not for a CAN board) | started again, with its tasks |
| `t1s_sock` | io-sock `/alt` with the 10BASE-T1S driver | sets the address, then the BPF device's access list (task `acl`) | started again, with its tasks |
| `t1s_gateway` | [config/start-gateway.sh.example](../config/start-gateway.sh.example) | waits for `/can/dev/socket` and `/alt/dev/bpf`, sets the access list, and runs the gateway as `qnxuser` | started again |

Copy the programs, drivers and files to one directory, change the paths
in both examples to it, save the start script as `start-gateway.sh`
and make it executable (`chmod +x start-gateway.sh`), and start the
module as root:

```sh
plms -d plms.conf            # check the file
plms -s gateway plms.conf
```

`plms` and its library `libplms.so.1` are part of the QNX SDP; copy them
to the target if its image does not have them. Killing `plms` leaves
the processes it started running; stop them by their process IDs.

The gateway does not need to start again when an io-sock instance does:
it closes the bus, and opens it again once the instance is back. The
start script is the component's command and runs the gateway in its own
process (`exec on -u`), so `plms` watches the gateway itself. A
configuration error ends the gateway at once each time, so `plms` gives
up after `max_tries`; `slog2info -b t1s_gateway` shows the error.

### Which user it runs as

The gateway runs as `qnxuser` (uid 1000 on the Raspberry Pi image). It
needs root for nothing of its own: CAN sockets, UDP sockets and the
local feed work for any user, and the BPF device works for any user
that its access list names. Root is needed only for the set-up around
it:

| Step | Needs root | Done by |
|---|---|---|
| start io-sock | yes | `can_sock`, `t1s_sock` |
| `ifconfig vcan0 create`, `mtu 72`, the 10BASE-T1S address | yes | `can_sock`, `t1s_sock` |
| `setfacl` on `/alt/dev/bpf` | yes | `t1s_sock` task `acl`, after every start of `/alt`; the start script, before each start of the gateway |
| run the gateway | no | the start script, with `on -u qnxuser` |

io-sock makes a new BPF device, for root only, whenever `/alt` starts.
That is why the access list is set in `t1s_sock`: the gateway keeps
running across a restart of `/alt` and needs the device open to it
again. Until then it logs `Permission denied` once and keeps trying.
To use another user, change `GW_USER` in the script and the uid in the
`acl` task.

The app channel needs no root either. `name_attach()` makes a public
channel, which needs the `public_channel` ability
(`PROCMGR_AID_PUBLIC_CHANNEL`); the QNX Abilities Reference lists it as
not privileged. If the gateway stops with `app channel …: name_attach:
Operation not permitted`, the system's security policy does not give
that ability to the gateway's user.

### Checks

With the module running, `can_sock` on `vcan0`, the demo configuration,
`CHASSIS_SPEED` written to `vcan0` in a loop, and (with `t1s_mode udp`)
`CABIN_STALK` sent with `gw-inject` in a loop, as in
[testing.md](testing.md):

| Action (root) | Pass |
|---|---|
| `pidin -p <gateway pid> -f anUW` | the gateway runs as uid 1000 |
| `SOCK=/can ifconfig vcan0 down`, then `up` | `can: up -> down`; status frames on 10BASE-T1S say CAN is down, and the 10BASE-T1S side keeps working; after `up`, `can: down -> up` and frames from CAN arrive on 10BASE-T1S again |
| `kill -9 <pid of the /can io-sock>` | `can: vcan0: Bad file descriptor; closing`; `plms` starts `/can` again and creates `vcan0`; `can: down -> up` without a restart of the gateway |
| `kill -9 <pid of the /alt io-sock>` | `t1s: …: Bad file descriptor; closing`; status frames on CAN say 10BASE-T1S is down; `plms` starts `/alt` again and runs `addr` and `acl`; `t1s: down -> up` without a restart of the gateway |
| `SOCK=/alt ifconfig lan865x0 down`, then `up` | `t1s: up -> down`, CAN keeps working; after `up`, `t1s: down -> up` |
| `kill -SEGV <pid of t1s-gateway>` | `plms` starts it again, as uid 1000; both buses come up, routes and status frames resume |
| add a line `bogus 1` to the file, then `kill -HUP <pid>` | the error in the log; the configuration in use stays, and frames are still routed |

The same checks pass with `status_interval 0` and no traffic: the health
checks find each fault without a frame to send.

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
| `can_sock` | path, or `""` | `""` | The prefix of the io-sock instance that runs the CAN driver, such as `/can`. `""` means the instance the gateway was started in (the `SOCK` environment variable, or the default one). The gateway sets `SOCK` only while it creates the CAN socket, so the two buses can be in different instances. |
| `t1s` | interface name | `lan865x0` | The 10BASE-T1S interface. |
| `t1s_mode` | `l2` or `udp` | `l2` | `l2` sends IEEE 1722 frames as raw Ethernet (EtherType 0x22F0) through BPF; `udp` sends the same packets over UDP port 17220. See [wire-format.md](wire-format.md). |
| `t1s_bpf` | path | `/dev/bpf` | `l2`: the BPF device of the io-sock instance that runs the 10BASE-T1S driver, such as `/alt/dev/bpf`. Each instance has its own. The gateway reads the interface's MAC address from the instance whose prefix is the part of the path before `/dev/bpf` (here `/alt`). |
| `t1s_dst` | MAC address | `91:e0:f0:00:01:00` | `l2`: the destination address of the frames the gateway sends. |
| `t1s_peer` | IPv4 address | none | `udp`: where the datagrams go, one address or the broadcast address of the subnet. Required in `udp` mode. |
| `t1s_sock` | path, or `""` | `""` | `udp`: the prefix of the io-sock instance of the 10BASE-T1S interface, for the UDP socket and the interface's MAC address. |
| `bus_id` | 0 to 31 | `1` | The `can_bus_id` the gateway writes into each ACF message. |
| `stream_index` | 0 to 65535 | `1` | The low 16 bits of the NTSCF `stream_id`; the upper 48 bits are the interface's MAC address. |
| `local_port` | 0 to 65535 | `0` | A UDP port on the loopback address that gets a copy of the frames routed to `local`, for a local display program, in the UDP format of [wire-format.md](wire-format.md). The socket is in the instance the gateway was started in. `0` turns it off. |
| `app_channel` | name, or `""` | `""` | Serve the [app channel](#the-app-channel) under this name, for local processes that read and send frames. Letters, digits, `.`, `_` and `-`, not starting with `.`, at most 47 characters. `""` turns it off. A change takes effect when the gateway starts again, not on SIGHUP. |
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

## The app channel

With `app_channel` set, local processes on the same machine read frames
from both buses and send frames to them through the gateway, with QNX
message passing, instead of opening the buses themselves. The gateway
attaches the name with `name_attach()`, so a process connects with
`name_open()` and sends requests with `MsgSend()`. The messages are in
[src/gw_app_msg.h](../src/gw_app_msg.h), a copy of the header that the
processes share. Its structures are in the host's byte order, so the
clients run on the same machine.

| Message | Request | Reply |
|---|---|---|
| `ZW_GW_WAIT` | up to 16 (bus, identifier) pairs, the last sequence number seen (0 for "from now on"), the last bus bits seen | up to 8 frames that match, newer than that number; the sequence number to give next; the bus bits; how many matching frames were lost before they were read |
| `ZW_GW_SEND` | one frame: bus, 11-bit identifier, length, `fd` | `EOK`; `ENETDOWN` if the bus is down or the frame did not go out; `EINVAL` for a bad bus, identifier or length |

How it works:

- **The ring.** Every frame that a bus delivers goes into a ring of the
  last 64 frames, each with a sequence number that goes up by one. The
  gateway's own frames, seen again on 10BASE-T1S, do not. A client asks
  for the frames after the last number it saw, so the gateway keeps no
  state for a client, and a client that starts again needs nothing from
  the gateway.
- **Replies come when there is news.** `ZW_GW_WAIT` is answered at once
  if the ring holds a matching frame the client has not seen, if
  matching frames were lost from the ring, if the bus bits differ from
  the ones in the request, or if the request's sequence number is newer
  than any the gateway has given out (the gateway started again).
  Otherwise the gateway holds the request and replies when news comes,
  so the client waits blocked on its reply and never polls. Up to 32
  requests are held at once; one more gets `EBUSY`.
- **Bus bits.** As in byte 0 of the status frame: bit 0 CAN up, bit 1
  10BASE-T1S up.
- **Frames.** Only 11-bit identifiers match and can be sent. `fd 0` is a
  classic frame of 0 to 8 bytes; `fd 1` is a CAN FD frame of a CAN FD
  length, sent with bit rate switching on CAN. A frame sent through the
  channel goes straight to its bus: no route sees it, and it is counted
  in the bus's `tx`.
- **Connections.** The `_IO_CONNECT` message of `name_open()` gets
  `EOK`; other I/O messages get `ENOSYS`. A client that is unblocked
  while it waits (by a signal or a timeout) gets `EINTR`, and its request
  is forgotten. When a client goes away, its held requests are
  forgotten.
- **Priority.** The channel has no `_NTO_CHF_FIXED_PRIORITY`, so the
  thread that receives runs at the priority of the client it serves.
- **Threads.** With the channel, the gateway's first thread receives on
  it, and a second thread, `event loop`, runs the `select()` loop over
  the buses and takes the signals. Both use the routing core, the ports
  and the ring under one mutex.

`gw-app` is a test client of the channel:

```sh
gw-app -w can:0x320,t1s:0x130        # print HAND_WHEEL and BODY_STATUS as they come
gw-app can 0x240 ff9c0007            # send WHEEL_CMD on CAN
gw-app -f t1s 0x330 0190001407000000ff9c000000000000
```

It prints `bus_up` with the bus bits when they change, `dropped` with
the number of lost frames, and each frame as bus, identifier,
`[length]`, bytes and `fd`. A frame the gateway refuses ends it with
the error, such as `gw-app: ZW_GW_SEND: Network is down`. `use gw-app`
lists the options.

If the name cannot be attached, for example because another process has
it, the gateway logs `app channel <name>: name_attach: <error>` and
exits with status 1.

## The layers configuration

[config/layers.conf.example](../config/layers.conf.example) sets up the
layered car bench: a body node on 10BASE-T1S with lights, a vent flap
and a speed needle, a chassis node on CAN FD with a steering wheel, a
speed knob and the front axle's servo, and local processes that read
and send frames through the app channel. The identifiers and payloads
are this project's own demo catalogue, not a standard. All 11-bit;
multi-byte fields are big-endian; a counter goes up by one per frame
and wraps from 255 to 0.

| Frame | Identifier | Bus | From → to | Bytes |
|---|---|---|---|---|
| `BODY_STATUS` | 0x130 | 10BASE-T1S | body node → processes, through the channel | 8: red, green, blue, brightness (0 to 100), hazard (0 or 1), vent (0 to 100 %), speed shown in km/h, counter |
| `LIGHT_CMD` | 0x230 | 10BASE-T1S | processes → body node, through the channel | 6: red, green, blue, brightness, hazard, counter |
| `VENT_CMD` | 0x232 | 10BASE-T1S | processes → body node, through the channel | 2: vent (0 or 100 %), counter |
| `HAND_WHEEL` | 0x320 | CAN | chassis node → processes, through the channel | 4: knob angle in 0.1° (int16), flags (bit 0: reading valid), counter |
| `WHEEL_CMD` | 0x240 | CAN | processes → chassis node, through the channel | 4: wheel angle in 0.1° (int16), 0, counter |
| `CHASSIS_SPEED` | 0x330 | CAN FD with bit rate switching | chassis node → processes, through the channel, and → body node by the route `speed` | 16: speed in 0.1 km/h (uint16), encoder count (int16), counter, three zeros, applied wheel angle in 0.1° (int16), six zeros |
| `GW_STATUS` | 0x7F0 | both | gateway → every bus | 2: see above |

Its one route, **`speed`**, passes `CHASSIS_SPEED` from CAN to the body
node unchanged and at once. Every other frame goes between a bus and the
processes through the app channel, with no route: the steering wheel's
frames reach the process that turns them into the axle's frames, which
it sends back to CAN through the channel.

## The demo configuration

[config/demo.conf.example](../config/demo.conf.example) sets up the demo
bench: a cabin node on 10BASE-T1S with a wiper stalk, and a chassis node
on CAN FD with a wiper servo and a speed knob. The nodes' applications
are not part of this release: any device that sends and receives these
frames can take their place, and [testing.md](testing.md) uses
`gw-inject` and QNX's CAN tools. The identifiers and payloads are this
project's own demo catalogue, not a standard:

| Frame | Identifier | From → to | Bytes |
|---|---|---|---|
| `CABIN_STALK` | 0x120 | cabin node → gateway (10BASE-T1S) | 2: stalk position (0 off, 1 interval, 2 low, 3 high), counter |
| `WIPER_CMD` | 0x220 | gateway → chassis node (CAN FD, with bit rate switching) and → cabin node | 2: wiper mode (0 park, 1 interval, 2 low, 3 high), counter |
| `CHASSIS_SPEED` | 0x330 | chassis node → gateway (CAN FD) → cabin node and local feed | 16: as in [the layers configuration](#the-layers-configuration) |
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

With the app channel, two more lines follow: the newest sequence number
in the ring, and the channel's counters.

```
ring: last 5120
app channel t1s-gateway: waits 410, held 402, replies 409, sends 395, sent 395, rejected 0, unblocked 1, gone 0, waiting 1
```

| Counter | Counts |
|---|---|
| `waits` | `ZW_GW_WAIT` requests |
| `held` | of those, requests held until there was news |
| `replies` | `ZW_GW_WAIT` replies |
| `sends` | `ZW_GW_SEND` requests |
| `sent` | of those, frames sent |
| `rejected` | requests answered with an error |
| `unblocked` | held requests whose client stopped waiting |
| `gone` | held requests whose client went away |
| `waiting` | requests held now |

A bus's `unrouted` counter also counts the frames that only the app
channel's clients read.
