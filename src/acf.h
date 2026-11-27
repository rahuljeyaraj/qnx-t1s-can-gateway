/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * IEEE 1722 codec: CAN and CAN FD frames carried in ACF CAN Brief and ACF
 * CAN messages inside an NTSCF (non-time-synchronous control format)
 * AVTPDU, sent as raw Ethernet or over UDP.
 *
 * The layout follows the field definitions of IEEE 1722-2016: the NTSCF
 * header (version 0), the ACF message header, and the ACF CAN and ACF CAN
 * Brief messages. All fields are big-endian. docs/wire-format.md draws the
 * layout.
 *
 * Portable C99: standard headers only, so the host tests build it as
 * well as the gateway and gw-inject.
 */

#ifndef ACF_H
#define ACF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gw_frame.h"

/* EtherType of IEEE 1722 AVTP frames. */
#define ACF_ETHERTYPE 0x22f0
/* IANA-registered UDP port for AVTP over UDP ("avtp"). */
#define ACF_UDP_PORT 17220

/*
 * IEEE 1722-2016 AVTP over UDP: each datagram starts with a 32-bit
 * encapsulation_sequence_num, followed by the AVTPDU.
 */
#define ACF_UDP_PREFIX_LEN 4

/*
 * IEEE 1722-2016 NTSCF header, version 0: 12 bytes.
 *   byte 0      subtype
 *   byte 1      sv (1 bit), version (3), r (1), ntscf_data_length bits 10-8
 *   byte 2      ntscf_data_length bits 7-0
 *   byte 3      sequence_num
 *   bytes 4-11  stream_id
 * ntscf_data_length counts the bytes of ACF messages after the header.
 */
#define ACF_NTSCF_HDR_LEN	 12
#define ACF_NTSCF_SUBTYPE	 0x82 /* NTSCF, subtype */
#define ACF_NTSCF_SV		 0x80 /* NTSCF, sv: stream_id valid */
#define ACF_NTSCF_VERSION_MASK	 0x70 /* NTSCF, version */
#define ACF_NTSCF_VERSION_SHIFT	 4
#define ACF_NTSCF_VERSION	 0	/* the only version decoded */
#define ACF_NTSCF_DATA_LEN_MASK	 0x07ff /* NTSCF, ntscf_data_length */
#define ACF_NTSCF_DATA_LEN_SHIFT 8	/* bits 10-8 sit in byte 1 */

/*
 * IEEE 1722-2016 ACF message header: the first 16 bits of every ACF
 * message hold acf_msg_type (7 bits) and acf_msg_length (9 bits, in
 * quadlets, counting the whole message including this header).
 */
#define ACF_MSG_HDR_LEN	   2
#define ACF_MSG_TYPE_SHIFT 9
#define ACF_MSG_LEN_MASK   0x01ff
#define ACF_QUADLET	   4

/* IEEE 1722-2016 ACF, acf_msg_type values the codec handles. */
#define ACF_MSG_CAN	  0x01 /* ACF CAN: header with message_timestamp */
#define ACF_MSG_CAN_BRIEF 0x02 /* ACF CAN Brief: header without it */

/*
 * IEEE 1722-2016 ACF CAN and ACF CAN Brief share their first 4 bytes:
 *   bytes 0-1   ACF message header
 *   byte 2      pad (2 bits), mtv, rtr, eff, brs, fdf, esi
 *   byte 3      reserved (3 bits), can_bus_id (5 bits)
 * ACF CAN then has message_timestamp (8 bytes) before the identifier;
 * ACF CAN Brief goes straight to it. The identifier is a 32-bit field
 * whose low 29 bits are can_identifier. The payload follows, then pad
 * zero bytes up to the next quadlet.
 */
#define ACF_CAN_HDR_LEN	      16 /* ACF CAN, up to the payload */
#define ACF_CAN_BRIEF_HDR_LEN 8	 /* ACF CAN Brief, up to the payload */
#define ACF_CAN_FLAGS_OFF     2	 /* the pad and flag bits */
#define ACF_CAN_BUS_OFF	      3	 /* can_bus_id */
#define ACF_CAN_ID_OFF	      12 /* ACF CAN, can_identifier */
#define ACF_CAN_BRIEF_ID_OFF  4	 /* ACF CAN Brief, can_identifier */

#define ACF_F_PAD_MASK	      0xc0 /* pad: zero bytes after the payload */
#define ACF_F_PAD_SHIFT	      6
#define ACF_F_MTV	      0x20 /* mtv: message_timestamp valid */
#define ACF_F_RTR	      0x10 /* rtr: remote frame */
#define ACF_F_EFF	      0x08 /* eff: 29-bit identifier */
#define ACF_F_BRS	      0x04 /* brs: CAN FD bit rate switch */
#define ACF_F_FDF	      0x02 /* fdf: CAN FD frame format */
#define ACF_F_ESI	      0x01 /* esi: CAN FD error state indicator */

#define ACF_CAN_BUS_ID_MASK   0x1f /* can_bus_id */

/*
 * The largest AVTPDU acf_encode() writes: the NTSCF header and one ACF CAN
 * Brief message with a 64-byte payload, which needs no pad.
 */
#define ACF_PDU_MAX (ACF_NTSCF_HDR_LEN + ACF_CAN_BRIEF_HDR_LEN + GW_MAX_DATA)

/* Per-sender state for acf_encode(). */
struct acf_tx {
	uint64_t stream_id; /* source MAC << 16 | index */
	uint8_t seq;	    /* sequence_num of the next AVTPDU; wraps */
	uint8_t can_bus_id; /* 0 to ACF_CAN_BUS_ID_MASK */
};

/* acf_decode() results. */
enum acf_err {
	ACF_OK,
	ACF_SHORT,	/* shorter than the NTSCF header */
	ACF_NOT_NTSCF,	/* subtype is not NTSCF */
	ACF_VERSION,	/* NTSCF version is not 0 */
	ACF_LENGTH,	/* ntscf_data_length beyond the buffer */
	ACF_MSG_LENGTH, /* acf_msg_length zero, too short or past the end */
	ACF_ID,		/* 11-bit identifier above GW_SFF_MASK */
	ACF_DLEN,	/* not a CAN or CAN FD payload length */
	ACF_FLAGS,	/* a remote frame in CAN FD format */
	ACF_N
};

/* What acf_decode() read from the NTSCF header. */
struct acf_rx_info {
	uint64_t stream_id; /* meaningful only if sv */
	uint8_t seq;
	bool sv;
};

/*
 * Called by acf_decode() once per ACF CAN or ACF CAN Brief message, with
 * the message's can_bus_id. f is valid only during the call.
 */
typedef void acf_frame_cb_t(void *arg, uint8_t can_bus_id,
    const struct gw_frame *f);

size_t acf_encode(struct acf_tx *tx, const struct gw_frame *f, uint8_t *buf,
    size_t buflen);
enum acf_err acf_decode(const uint8_t *buf, size_t len,
    struct acf_rx_info *info, acf_frame_cb_t *cb, void *arg,
    uint32_t *unknown_types);
size_t acf_udp_wrap(uint32_t seq, uint8_t *buf);
size_t acf_udp_unwrap(const uint8_t *buf, size_t len, uint32_t *seq);
bool acf_fd_len_ok(uint8_t len);

#endif /* ACF_H */
