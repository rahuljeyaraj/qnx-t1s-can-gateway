<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Architecture

`t1s-gateway` is one QNX process. Most of it is plain C99 that knows
nothing about QNX, so it builds and is tested on any machine; only the
ports to the two buses, the app channel and the process around them use
QNX headers. It has one thread, or two with the app channel: the event
loop, and the thread that serves local processes.

```
 io-sock "/can"                          io-sock "/alt"
 SocketCAN module + CAN FD driver        10BASE-T1S driver (devs-lan865x)
        |  can0: CAN_RAW socket                 |  lan865x0: BPF device
        |                                       |  (or UDP port 17220)
 +------v---------------------------------------v-------------------+
 | src/gw_main.c  process: select() loop, signals, reload, threads  |  QNX
 | src/gw_can.c   CAN port: SocketCAN raw socket, error frames      |  QNX
 | src/gw_eth.c   T1S port: BPF (0x22F0) or UDP; local feed         |  QNX
 | src/gw_chan.c  app channel: name_attach(), MsgReceive(), replies |  QNX
 | src/gw_qnx.c   clock, slog2 log, io-sock choice, signals         |  QNX
 +------------------------- struct gw_env --------------------------+
 | src/gw_app.c   app messages: checks, news, replies, held table   |  C11
 | src/gw.c       core: bus states, dispatch, timers, status        |  C99
 | src/route.c    routing: match, rewrite, map, rate, timeout       |  C99
 | src/ring.c     the last 64 frames the buses delivered            |  C99
 | src/conf.c     configuration parser                              |  C99
 | src/acf.c      IEEE 1722 NTSCF and ACF CAN codec                 |  C99
 +------------------------------------------------------------------+
        ^ MsgSend() from local processes (name_open("t1s-gateway"))
   tests/: the portable layers on the host, with a fake two-bus bench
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
  the next health check as its timeout. It puts every frame a bus
  delivers into the frame ring.

**Frame ring** (`src/ring.c`). The last 64 frames the buses delivered,
each with a sequence number, and the bus and identifier of the last
1024, so that a reader that fell behind learns how many frames it
missed.

**App channel** (`src/gw_app.c`, `src/gw_chan.c`). A QNX message-passing
channel, attached by name, through which local processes wait for frames
from the ring and send frames to a bus
([usage.md](usage.md#the-app-channel)). `gw_app.c` checks the requests,
decides when a held request has news and fills the replies; it builds on
the host for the tests. `gw_chan.c` receives, holds the requests that
have no news yet, and replies.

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
so it needs no SocketCAN header; the CAN port converts. The core has no
lock: its callers make sure that one call runs at a time, and the send
function must not call back into it.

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

### Through the app channel

In the layers configuration, the steering wheel's frame takes a local
process on the way, and no route:

```
 chassis node --CAN--> CAN port --> ring <-- ZW_GW_WAIT -- steering process
              0x320                  |  reply: 0x320       |
                                     |                     | WHEEL_CMD
 chassis node <--CAN-- CAN port <-- core <-- ZW_GW_SEND ---+
              0x240     (gw_send(): straight to the bus, counted in tx)
```

1. **Receive.** The CAN port reads `HAND_WHEEL`. The event loop puts it
   into the ring and passes it to the core, where no route takes it.
2. **Wake.** At the end of the pass the event loop sees a new sequence
   number and, as a request is held, sends the channel a pulse.
3. **Reply.** The channel thread finds that the steering process's held
   `ZW_GW_WAIT` wants the frame and replies with it.
4. **Send.** The steering process sends `WHEEL_CMD` with `ZW_GW_SEND`. The
   channel thread puts it on CAN through the core and replies `EOK`.

## Threads

Without `app_channel`, the gateway has one thread, which runs the event
loop. With it, it has two:

| Thread | Name | Waits in | Does |
|---|---|---|---|
| 1, the main thread | `app channel` | `MsgReceive()` | serves local processes, at the priority of the client it serves |
| 2 | `event loop` | `select()` | reads the buses, runs the routes and timers, opens, checks and closes the ports, takes the signals |

The first thread is the one that receives, so tools that show a
process's first thread show the server's state. One mutex guards the
core, the ports and the ring. The event loop holds it except while it
waits in `select()`; the channel thread holds it while it handles one
message or pulse. Its replies never wait for anything, so a held
request costs no thread. Only the event loop opens and closes ports, so
its descriptors stay valid while it waits. A send from the channel that
finds a port broken leaves the error for the event loop, which closes
the port on its next pass.

## Testing on the host

`make check` builds the portable layers with the host compiler and runs:

- unit tests of the codec, the parser, the routing table, the core, the
  frame ring and the app channel's messages;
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

  and the same bench with the layers file (`tests/test_layers.c`).

CI runs them with the address and undefined-behaviour sanitizers.
