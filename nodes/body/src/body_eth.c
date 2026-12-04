/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The body node's Ethernet frames. See body_eth.h.
 *
 * The decoder takes bytes from the network: it checks the length before
 * reading the header, and acf_decode() checks the rest.
 *
 * Portable C99: standard headers only.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "acf.h"
#include "body_eth.h"
#include "gw_frame.h"

/* What body_eth_decode() passes through acf_decode() to its callback. */
struct rx_ctx {
	const struct body_eth *e;
	body_eth_cb_t *cb;
	void *arg;
	uint32_t *other_bus;
};

/*
 * Sets up e to send from address src to address dst, both
 * BODY_ETH_ADDR_LEN bytes, with can_bus_id bus_id. The gateway accepts
 * only messages with its own bus_id, so the two must match.
 */
void
body_eth_init(struct body_eth *e, const uint8_t *dst, const uint8_t *src,
    uint8_t bus_id)
{
	uint64_t mac = 0;
	int i;

	memset(e, 0, sizeof(*e));
	memcpy(e->dst, dst, BODY_ETH_ADDR_LEN);
	memcpy(e->src, src, BODY_ETH_ADDR_LEN);
	e->bus_id = bus_id;
	for (i = 0; i < BODY_ETH_ADDR_LEN; i++)
		mac = mac << 8 | src[i];
	e->tx.stream_id = mac << 16 | BODY_ETH_STREAM_INDEX;
	e->tx.can_bus_id = bus_id;
}

/*
 * Writes f to buf as one whole Ethernet frame, padded to
 * BODY_ETH_MIN_LEN. Uses and advances the NTSCF sequence number.
 *
 * Called from the node's main loop. Returns the frame's length, or 0 if f
 * cannot be sent (see acf_encode()) or buflen is shorter than
 * BODY_ETH_MAX_LEN.
 */
size_t
body_eth_encode(struct body_eth *e, const struct gw_frame *f, uint8_t *buf,
    size_t buflen)
{
	size_t n, len;

	if (buflen < BODY_ETH_MAX_LEN)
		return (0);
	memcpy(buf + BODY_ETH_DST_OFF, e->dst, BODY_ETH_ADDR_LEN);
	memcpy(buf + BODY_ETH_SRC_OFF, e->src, BODY_ETH_ADDR_LEN);
	buf[BODY_ETH_TYPE_OFF] = (uint8_t)(ACF_ETHERTYPE >> 8);
	buf[BODY_ETH_TYPE_OFF + 1] = (uint8_t)ACF_ETHERTYPE;
	n = acf_encode(&e->tx, f, buf + BODY_ETH_HDR_LEN,
	    buflen - BODY_ETH_HDR_LEN);
	if (n == 0)
		return (0);
	len = BODY_ETH_HDR_LEN + n;
	if (len < BODY_ETH_MIN_LEN) {
		memset(buf + len, 0, BODY_ETH_MIN_LEN - len);
		len = BODY_ETH_MIN_LEN;
	}
	return (len);
}

/* acf_decode() callback: passes on the frames sent on our bus. */
static void
rx_msg(void *arg, uint8_t can_bus_id, const struct gw_frame *f)
{
	struct rx_ctx *c = arg;

	if (can_bus_id != c->e->bus_id) {
		if (c->other_bus != NULL)
			(*c->other_bus)++;
		return;
	}
	c->cb(c->arg, f);
}

/*
 * Decodes one Ethernet frame of len bytes, from its destination address
 * on, and calls cb once per CAN frame in it with the node's can_bus_id.
 * Frames for other bus IDs are skipped and counted in *other_bus (if not
 * NULL).
 *
 * Called from the node's receive task. Returns BODY_ETH_OK or why the
 * frame was not decoded; with BODY_ETH_ACF, the messages before the
 * malformed one have been passed to cb. Never reads outside
 * buf[0..len).
 */
enum body_eth_err
body_eth_decode(const struct body_eth *e, const uint8_t *buf, size_t len,
    body_eth_cb_t *cb, void *arg, uint32_t *other_bus)
{
	struct rx_ctx c = { e, cb, arg, other_bus };
	unsigned type;

	if (len < BODY_ETH_HDR_LEN)
		return (BODY_ETH_SHORT);
	type = (unsigned)buf[BODY_ETH_TYPE_OFF] << 8 |
	    buf[BODY_ETH_TYPE_OFF + 1];
	if (type != ACF_ETHERTYPE)
		return (BODY_ETH_TYPE);
	if (memcmp(buf + BODY_ETH_SRC_OFF, e->src, BODY_ETH_ADDR_LEN) == 0)
		return (BODY_ETH_SELF);
	if (acf_decode(buf + BODY_ETH_HDR_LEN, len - BODY_ETH_HDR_LEN, NULL,
		rx_msg, &c, NULL) != ACF_OK)
		return (BODY_ETH_ACF);
	return (BODY_ETH_OK);
}

static int
hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return (c - '0');
	if (c >= 'a' && c <= 'f')
		return (c - 'a' + 10);
	if (c >= 'A' && c <= 'F')
		return (c - 'A' + 10);
	return (-1);
}

/*
 * Parses a MAC address written as six pairs of hex digits separated by
 * colons, such as "02:00:00:00:00:02", into mac (BODY_ETH_ADDR_LEN
 * bytes). Returns false, leaving mac unchanged, if s is not one.
 *
 * Called at start-up with the address setting.
 */
bool
body_parse_mac(const char *s, uint8_t *mac)
{
	uint8_t out[BODY_ETH_ADDR_LEN];
	int hi, lo, i;

	for (i = 0; i < BODY_ETH_ADDR_LEN; i++) {
		hi = hex_digit(s[0]);
		lo = hi < 0 ? -1 : hex_digit(s[1]);
		if (lo < 0)
			return (false);
		out[i] = (uint8_t)(hi << 4 | lo);
		s += 2;
		if (*s != (i == BODY_ETH_ADDR_LEN - 1 ? '\0' : ':'))
			return (false);
		s++;
	}
	memcpy(mac, out, sizeof(out));
	return (true);
}
