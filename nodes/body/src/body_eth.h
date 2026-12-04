/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The body node's Ethernet frames on 10BASE-T1S: one IEEE 1722 NTSCF
 * packet with one ACF CAN Brief message behind an Ethernet header with
 * EtherType 0x22F0, as the gateway sends and expects them (the gateway's
 * docs/wire-format.md). The packet itself is built and read by the
 * gateway's codec, src/acf.c.
 *
 * Portable C99: standard headers only, so the host tests build it as well
 * as the firmware.
 */

#ifndef BODY_ETH_H
#define BODY_ETH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "acf.h"
#include "gw_frame.h"

#define BODY_ETH_ADDR_LEN 6
/* Destination address, source address, EtherType. */
#define BODY_ETH_DST_OFF  0
#define BODY_ETH_SRC_OFF  6
#define BODY_ETH_TYPE_OFF 12
#define BODY_ETH_HDR_LEN  14
/*
 * The shortest Ethernet frame without its frame check sequence (IEEE
 * 802.3, minFrameSize less the FCS). Shorter frames are padded with zero
 * bytes, which the receiver skips: ntscf_data_length says where the packet
 * ends.
 */
#define BODY_ETH_MIN_LEN 60
/* The longest frame body_eth_encode() writes. */
#define BODY_ETH_MAX_LEN (BODY_ETH_HDR_LEN + ACF_PDU_MAX)

/*
 * stream_id = source address << 16 | BODY_ETH_STREAM_INDEX, the form the
 * gateway uses for its own packets.
 */
#define BODY_ETH_STREAM_INDEX 1

/* The node's addresses and its sending state. */
struct body_eth {
	uint8_t dst[BODY_ETH_ADDR_LEN]; /* where the node sends */
	uint8_t src[BODY_ETH_ADDR_LEN]; /* the node's own address */
	uint8_t bus_id;			/* can_bus_id, sent and accepted */
	struct acf_tx tx;
};

/* body_eth_decode() results. */
enum body_eth_err {
	BODY_ETH_OK,
	BODY_ETH_SHORT, /* shorter than the Ethernet header */
	BODY_ETH_TYPE,	/* not EtherType 0x22F0 */
	BODY_ETH_SELF,	/* from the node's own address */
	BODY_ETH_ACF,	/* acf_decode() refused the packet */
	BODY_ETH_N
};

/* Called once per CAN frame in a packet. f is valid only during the call. */
typedef void body_eth_cb_t(void *arg, const struct gw_frame *f);

void body_eth_init(struct body_eth *e, const uint8_t *dst, const uint8_t *src,
    uint8_t bus_id);
size_t body_eth_encode(struct body_eth *e, const struct gw_frame *f,
    uint8_t *buf, size_t buflen);
enum body_eth_err body_eth_decode(const struct body_eth *e, const uint8_t *buf,
    size_t len, body_eth_cb_t *cb, void *arg, uint32_t *other_bus);
bool body_parse_mac(const char *s, uint8_t *mac);

#endif /* BODY_ETH_H */
