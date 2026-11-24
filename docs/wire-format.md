<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Wire format on 10BASE-T1S

The gateway carries CAN and CAN FD frames on the 10BASE-T1S bus in the
IEEE 1722 format for control data: an NTSCF (non-time-synchronous
control format) packet holding ACF CAN Brief messages. Any device that
speaks this format can take part, and Wireshark decodes it. The codec is
`src/acf.c`; the node applications build the same file.

This page describes the layout in our own words and names the IEEE
1722-2016 fields, so it can be checked against the standard. It is not a
copy of the standard.

## Layers

```
Ethernet II   destination, source, EtherType 0x22F0
 └ NTSCF      12-byte header, version 0
    └ ACF     one or more messages, each a whole number of 4-byte quadlets
       └ ACF CAN Brief: 8-byte header, CAN payload, 0 to 3 pad bytes
```

The gateway sends one CAN frame per packet, in one ACF CAN Brief message.
On receive it accepts several messages per packet.

### Ethernet

| Field | Value the gateway sends |
|---|---|
| Destination | `91:E0:F0:00:01:00` by default |
| Source | the MAC address of the 10BASE-T1S interface |
| EtherType | `0x22F0` (IEEE 1722) |

The packets are not VLAN-tagged. The destination is a multicast address
from the block IEEE 1722 sets aside for dynamically allocated stream
addresses. The gateway uses it on a closed bus without running the
allocation protocol (MAAP), so pick another address from that block if
something else on the bus already uses it.

### UDP instead of Ethernet

In UDP mode the same NTSCF packet goes in a UDP datagram to port 17220,
the IANA port for IEEE 1722 over UDP, behind a 4-byte prefix:

| Bytes | Field | Notes |
|---|---|---|
| 0–3 | `encapsulation_sequence_num` | big-endian, one more for each datagram |
| 4– | NTSCF packet | as below |

### NTSCF header (version 0)

All multi-byte fields are big-endian. Bit 7 is the most significant bit
of a byte.

| Byte | Bits | Field | Sent | Checked on receive |
|---|---|---|---|---|
| 0 | 7–0 | `subtype` | `0x82` (NTSCF) | must be `0x82` |
| 1 | 7 | `sv`, stream ID valid | 1 | reported to the caller |
| 1 | 6–4 | `version` | 0 | must be 0 |
| 1 | 3 | reserved | 0 | ignored |
| 1–2 | 10 bits + 8 bits | `ntscf_data_length`: bytes of ACF messages after this header | | must fit in the packet |
| 3 | 7–0 | `sequence_num` | one more for each packet, wrapping from 255 to 0 | reported to the caller |
| 4–11 | | `stream_id` | the source MAC address followed by `0x0001` | reported to the caller |

Bytes after the ACF messages, such as the padding that brings a short
Ethernet frame up to 60 bytes, are ignored.

### ACF message header

Every ACF message starts with 16 bits:

| Bits | Field | Meaning |
|---|---|---|
| 15–9 | `acf_msg_type` | `0x01` ACF CAN, `0x02` ACF CAN Brief, other values other buses |
| 8–0 | `acf_msg_length` | length of the whole message in quadlets, this header included |

Messages of types other than `0x01` and `0x02` are skipped and counted.

### ACF CAN Brief message (type 0x02)

| Byte | Bits | Field | Meaning |
|---|---|---|---|
| 0–1 | | message header | type `0x02`, length |
| 2 | 7–6 | `pad` | number of zero bytes after the payload |
| 2 | 5 | `mtv` | timestamp valid; sent as 0 |
| 2 | 4 | `rtr` | remote frame |
| 2 | 3 | `eff` | 29-bit identifier |
| 2 | 2 | `brs` | CAN FD bit rate switch |
| 2 | 1 | `fdf` | CAN FD frame |
| 2 | 0 | `esi` | CAN FD error state indicator |
| 3 | 7–5 | reserved | 0 |
| 3 | 4–0 | `can_bus_id` | 1 by default, set in the configuration |
| 4–7 | 31–29 | reserved | 0 |
| 4–7 | 28–0 | `can_identifier` | 11-bit or 29-bit CAN identifier |
| 8– | | payload | 0 to 64 bytes, then `pad` zero bytes |

The payload length is not sent as such: it is `acf_msg_length` × 4,
minus the 8-byte header, minus `pad`. The sender picks `pad` so that the
message ends on a quadlet.

### ACF CAN message (type 0x01)

The gateway accepts this type but never sends it. It is the same as ACF
CAN Brief except that an 8-byte `message_timestamp` sits between byte 3
and the identifier, so the header is 16 bytes. The gateway forwards
frames as they arrive and ignores the timestamp.

## Which frames are valid

The encoder refuses, and the decoder rejects, any frame that could not
be sent on a CAN or CAN FD bus:

| Rule | Decoder result |
|---|---|
| A classic frame (`fdf` = 0) carries 0 to 8 bytes | `ACF_DLEN` |
| A CAN FD frame carries 0 to 8, 12, 16, 20, 24, 32, 48 or 64 bytes | `ACF_DLEN` |
| With `eff` = 0 the identifier is at most `0x7FF` | `ACF_ID` |
| A remote frame (`rtr`) is classic and has no data. The data length it asks for has no field in this format, so it is lost. | `ACF_FLAGS` (CAN FD), `ACF_DLEN` (data) |

The decoder also stops on a packet whose lengths do not add up: shorter
than the NTSCF header (`ACF_SHORT`), `ntscf_data_length` past the end of
the packet (`ACF_LENGTH`), or a message whose `acf_msg_length` is 0,
runs past `ntscf_data_length` or is shorter than its own header
(`ACF_MSG_LENGTH`). The messages before the bad one have been delivered;
none after it are. A packet whose `subtype` is not NTSCF gives
`ACF_NOT_NTSCF`, and one with an NTSCF version other than 0 gives
`ACF_VERSION`.

On receive, `brs` and `esi` in a classic frame are cleared, as they
have no meaning there; the frame is kept. The encoder refuses such a
frame.

## Example

A classic frame with identifier `0x120` and data `02 07`, sent by
`02:00:00:00:00:01` with sequence number `0x10`, as a 60-byte Ethernet
frame:

```
91 E0 F0 00 01 00  02 00 00 00 00 01  22 F0     Ethernet: dst, src, EtherType
82 80 0C 10                                     subtype, sv=1 version=0, length 12, seq 0x10
02 00 00 00 00 01 00 01                         stream_id
04 03                                           type 0x02, length 3 quadlets
80 01                                           pad 2, no flags; can_bus_id 1
00 00 01 20                                     identifier 0x120
02 07 00 00                                     data, 2 pad bytes
00 × 22                                         Ethernet padding to 60 bytes
```

The host tests check the codec against this frame and others like it
(`tests/acf_vectors.c`). To look at them in Wireshark, write them to a
capture file:

```sh
make -C tests pcap
```

and open `build/host/acf-golden.pcap`. Wireshark shows each packet as
IEEE 1722, NTSCF, then ACF CAN Brief or ACF CAN with its identifier,
flags and data. The third packet is the UDP form, to port 17220.

## Versions of IEEE 1722

The gateway uses the formats of IEEE 1722-2016. IEEE 1722-2025 adds an
NTSCF version 1 header and new message types, among them CAN and CAN
Brief "V2" and CAN XL. These are not supported yet: a version 1 packet
is rejected with `ACF_VERSION`, and messages of the new types are
skipped and counted like any other unknown type.
