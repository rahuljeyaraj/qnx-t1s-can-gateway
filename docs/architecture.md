<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Architecture

`t1s-gateway` is one QNX process with one thread. Most of it is plain
C99 that knows nothing about QNX, so it builds and is tested on any
machine; only the ports to the two buses and the process around them
use QNX headers.

```
 io-sock "/can"                          io-sock "/t1s"
 SocketCAN module + CAN FD driver        10BASE-T1S driver (devs-lan865x)
        |  can0: CAN_RAW socket                 |  lan865x0: BPF device
        |                                       |  (or UDP port 17220)
 +------v---------------------------------------v-------------------+
 | src/gw_main.c  process: select() loop, signals, reload           |  QNX
 | src/gw_can.c   CAN port: SocketCAN raw socket, error frames      |  QNX
 | src/gw_eth.c   T1S port: BPF (0x22F0) or UDP; local feed         |  QNX
 | src/gw_qnx.c   clock, slog2 log, io-sock choice, signals         |  QNX
 +------------------------- struct gw_env --------------------------+
 | src/gw.c       core: bus states, dispatch, timers, status        |  C99
 | src/route.c    routing: match, rewrite, map, rate, timeout       |  C99
 | src/conf.c     configuration parser                              |  C99
 | src/acf.c      IEEE 1722 NTSCF and ACF CAN codec                 |  C99
 +------------------------------------------------------------------+
   tests/: the C99 layers on the host, with a fake two-bus bench
   in place of the ports
```


## Layers

**Codec** (`src/acf.c`). Turns one CAN or CAN FD frame into one IEEE
1722 packet and back. [wire-format.md](wire-format.md) describes the
bytes. It is plain C99, so it can be built for other devices too.

**Configuration parser** (`src/conf.c`). Reads the file described in
[usage.md](usage.md) into one structure: the interface settings and the
routing table. It reports the first error with its file and line, and
checks the routes as a whole once the file is read, for example that no
route can send a frame back to the bus it came from.

**Routing table** (`src/route.c`). Decides where a frame goes and what it
looks like there: matching by identifier and mask, the new identifier,
the CAN FD format on CAN, the byte map, the minimum interval and the
timeout frame. It does no I/O: it hands each frame to send to a function
the core gives it.

**Gateway core** (`src/gw.c`). Takes the frames the ports receive, runs
them through the routing table, and sends the results to the buses that
are up. It keeps a state for each bus (down, up, or error passive for
CAN), counts what happens to every frame, sends the gateway status
frame, and tells the process loop when its next timer is due.

**Ports and process** (QNX only).

- The **CAN port** (`src/gw_can.c`) uses a SocketCAN raw socket bound
  to one interface, with CAN FD frames on and the error frames for
  bus-off, restart, error passive and missing acknowledgements. Bus-off
  takes the bus down until the controller restarts; error passive is a
  state of its own in which frames are still sent. Our own frames never
  come back to the socket, but other programs on the machine see them.
- The **10BASE-T1S port** (`src/gw_eth.c`) writes each frame as one
  Ethernet frame to the BPF device of its io-sock instance, and reads
  only frames from other nodes, filtered by EtherType in BPF. In UDP
  mode it uses a socket on port 17220. It drops ACF messages for
  another `can_bus_id`, and marks packets with our MAC address or our
  `stream_id` as our own. The same file sends the local feed.
- The **platform** (`src/gw_qnx.c`) gives the clock, the log (slog2,
  and stderr), the choice of io-sock instance for each socket (`SOCK`
  set around the `socket()` call), and a pipe that turns signals into
  something `select()` can wait for.
- The **process** (`src/gw_main.c`) runs one `select()` loop over the
  CAN socket, the 10BASE-T1S descriptor and the signal pipe, with the
  soonest of the core's next timer, the next try to reopen a port and
  the next health check as its timeout.

Each bus can run in its own io-sock instance, so either stack can stop
and come back while the other bus keeps working. A port never closes
itself and never calls the core: when a read or a write shows that its
interface or its instance has gone, it keeps the error, and the loop
closes the port after the core's call has returned, reports the bus as
down, and tries to open it again every `reopen` milliseconds. A quiet
bus has no read or write to fail, so the loop also runs each port's
health check (`gw_can_check()`, `gw_eth_check()`: an ioctl on the
descriptor and the interface's flags and media status) every `reopen`
milliseconds, and when `select()` reports a bad descriptor.

`gw-inject` (`tools/gw-inject.c`) is built from the same 10BASE-T1S port
and codec. [testing.md](testing.md) uses it to test the gateway on the
target without another node.

## The seam between the core and the platform

The core needs three things from the platform, passed in `struct
gw_env` (`src/gw.h`):

- **send** one frame on a bus. It returns 0 or an error number, and the
  core never retries.
- **now**, a monotonic clock in milliseconds.
- **log** one message.

The core has its own frame type, `struct gw_frame` (`src/gw_frame.h`),
so it needs no SocketCAN header; the CAN port converts. The core is
called from one thread only, and the send function must not call back
into it.

The ports report bus states to the core with `gw_bus_state()`, and pass
each frame they read to `gw_input()`, marking the gateway's own frames
that the 10BASE-T1S port sees again on the shared medium. The process
calls `gw_tick()` whenever it wakes, and sleeps until
`gw_next_deadline_ms()` at the latest.

## The path of a frame

Here is the wiper rule of the demo, from the cabin node's stalk to the
chassis node's wiper:

```
 cabin node --10BASE-T1S--> T1S port --> core --> routing --> CAN port --CAN FD--> chassis node
            0x120 02 07     decode       |        "stalk":    write
            (ACF CAN Brief)              |        0x220, map,
                                         |        FD + BRS
                                         +--> routing --> T1S port --10BASE-T1S--> cabin node
                                                  0x220 02 07, classic   (shows the mode)
```

1. **Receive.** The 10BASE-T1S port reads an IEEE 1722 packet and the
   codec takes the CAN frame out of it. The gateway's own packets are
   counted and ignored.
2. **Match.** For each destination bus, the first route that matches
   the frame and sends there takes it. A frame no route takes is
   counted and dropped: the table is closed by default.
3. **Change.** The new identifier and the byte map apply to every
   destination; the CAN FD format and bit rate switching only to the
   copy for CAN. A frame that would have to be cut to fit is dropped.
4. **Rate.** Within the route's minimum interval, only the newest frame
   is kept, and it goes out when the interval ends.
5. **Send.** Each destination that is up gets the frame. For a bus that
   is down the frame is counted and dropped, with nothing kept to send
   later. A failed send is counted and not retried.
6. **Timeout.** If the stalk goes quiet, the route sends its park frame
   once to every destination.

The speed rule takes the same path the other way: from CAN to
10BASE-T1S and the local feed.

## Testing on the host

`make check` builds the C99 layers with the host compiler and runs:

- unit tests of the codec, the parser, the routing table and the core;
- the demo scenarios on a fake bench (`tests/bench.c`): fake CAN,
  10BASE-T1S and local buses and a fake clock behind `struct gw_env`,
  driven by short scripts such as this one, with the demo file:

  ```
  at 10 t1s 0x120 01 01
  expect can fd brs 0x220 01 01
  expect t1s 0x220 01 01
  at 15 t1s 0x120 02 02
  at 29 none
  at 30 expect can fd brs 0x220 02 02
  expect t1s 0x220 02 02
  ```

CI runs them with the address and undefined-behaviour sanitizers.
