/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * IEEE 1722 NTSCF + ACF CAN codec. See acf.h for the layout.
 *
 * The decoder takes bytes from the network, so every read is checked
 * against the bytes the caller passed, and every length field is checked
 * against the bytes left before it is used.
 *
 * Portable C99: standard headers only.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "acf.h"
#include "gw_frame.h"

static void
put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static void
put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void
put_be64(uint8_t *p, uint64_t v)
{
	put_be32(p, (uint32_t)(v >> 32));
	put_be32(p + 4, (uint32_t)v);
}

static uint16_t
get_be16(const uint8_t *p)
{
	return ((uint16_t)(p[0] << 8 | p[1]));
}

static uint32_t
get_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	    (uint32_t)p[2] << 8 | (uint32_t)p[3]);
}

static uint64_t
get_be64(const uint8_t *p)
{
	return ((uint64_t)get_be32(p) << 32 | get_be32(p + 4));
}

/*
 * Returns true if len is a CAN FD payload length: 0 to 8, 12, 16, 20, 24,
 * 32, 48 or 64 bytes (the lengths DLC values 0 to 15 stand for in ISO
 * 11898-1:2015). ACF CAN carries the length in bytes, not as a DLC, so a
 * frame with any other length cannot be sent on CAN FD.
 */
bool
acf_fd_len_ok(uint8_t len)
{
	if (len <= GW_MAX_DATA_CLASSIC)
		return (true);
	if (len <= 24)
		return (len % 4 == 0);
	return (len == 32 || len == 48 || len == GW_MAX_DATA);
}

/*
 * Returns true if f is a frame CAN or CAN FD can carry, and so a frame
 * acf_encode() sends and acf_decode() hands out.
 */
static bool
frame_ok(const struct gw_frame *f)
{
	bool fd = (f->flags & GW_F_FD) != 0;

	if ((f->flags & ~GW_F_ALL) != 0)
		return (false);
	if ((f->flags & GW_F_EFF) != 0) {
		if (f->id > GW_EFF_MASK)
			return (false);
	} else if (f->id > GW_SFF_MASK)
		return (false);
	if (fd) {
		/* CAN FD has no remote frames. */
		if ((f->flags & GW_F_RTR) != 0 || !acf_fd_len_ok(f->len))
			return (false);
	} else {
		/* Bit rate switch and error state exist only in CAN FD. */
		if ((f->flags & (GW_F_BRS | GW_F_ESI)) != 0)
			return (false);
		if (f->len > GW_MAX_DATA_CLASSIC)
			return (false);
		/*
		 * A remote frame has no data. The DLC it requests has no
		 * field in ACF CAN, so the frame carries length 0.
		 */
		if ((f->flags & GW_F_RTR) != 0 && f->len != 0)
			return (false);
	}
	return (true);
}

/*
 * Encodes f as one NTSCF version 0 AVTPDU holding one ACF CAN Brief
 * message, starting at buf (the byte after the EtherType, or after the
 * UDP prefix). Uses and then advances tx->seq.
 *
 * Called from the T1S port and the node applications. Returns the number
 * of bytes written, or 0 if f is not a valid CAN or CAN FD frame (see
 * frame_ok()), tx->can_bus_id does not fit its field, or buflen is too
 * small. ACF_PDU_MAX bytes are always enough.
 */
size_t
acf_encode(struct acf_tx *tx, const struct gw_frame *f, uint8_t *buf,
    size_t buflen)
{
	uint8_t *m;
	size_t mlen, pad, total;
	uint8_t flags;

	if (!frame_ok(f) || tx->can_bus_id > ACF_CAN_BUS_ID_MASK)
		return (0);
	mlen = ACF_CAN_BRIEF_HDR_LEN + f->len;
	pad = (ACF_QUADLET - mlen % ACF_QUADLET) % ACF_QUADLET;
	mlen += pad;
	total = ACF_NTSCF_HDR_LEN + mlen;
	if (buflen < total)
		return (0);

	buf[0] = ACF_NTSCF_SUBTYPE;
	buf[1] = (uint8_t)(ACF_NTSCF_SV |
	    ACF_NTSCF_VERSION << ACF_NTSCF_VERSION_SHIFT |
	    mlen >> ACF_NTSCF_DATA_LEN_SHIFT);
	buf[2] = (uint8_t)mlen;
	buf[3] = tx->seq;
	put_be64(buf + 4, tx->stream_id);

	m = buf + ACF_NTSCF_HDR_LEN;
	put_be16(m,
	    (uint16_t)(ACF_MSG_CAN_BRIEF << ACF_MSG_TYPE_SHIFT |
		mlen / ACF_QUADLET));
	flags = (uint8_t)(pad << ACF_F_PAD_SHIFT);
	if ((f->flags & GW_F_RTR) != 0)
		flags |= ACF_F_RTR;
	if ((f->flags & GW_F_EFF) != 0)
		flags |= ACF_F_EFF;
	if ((f->flags & GW_F_BRS) != 0)
		flags |= ACF_F_BRS;
	if ((f->flags & GW_F_FD) != 0)
		flags |= ACF_F_FDF;
	if ((f->flags & GW_F_ESI) != 0)
		flags |= ACF_F_ESI;
	m[ACF_CAN_FLAGS_OFF] = flags;
	m[ACF_CAN_BUS_OFF] = tx->can_bus_id;
	/* The reserved bits above can_identifier are sent as zero. */
	put_be32(m + ACF_CAN_BRIEF_ID_OFF, f->id);
	memcpy(m + ACF_CAN_BRIEF_HDR_LEN, f->data, f->len);
	memset(m + ACF_CAN_BRIEF_HDR_LEN + f->len, 0, pad);

	tx->seq++;
	return (total);
}

/*
 * Decodes one ACF CAN or ACF CAN Brief message of mlen bytes at m (mlen
 * is acf_msg_length in bytes, already checked against the bytes left)
 * and passes the frame to cb. Returns ACF_OK or the reason the message
 * is malformed.
 */
static enum acf_err
decode_can(const uint8_t *m, size_t mlen, unsigned type, acf_frame_cb_t *cb,
    void *arg)
{
	struct gw_frame f;
	size_t hdr, id_off, pad, dlen;
	uint8_t flags;

	if (type == ACF_MSG_CAN) {
		/*
		 * message_timestamp is not used: the gateway forwards frames
		 * as they arrive and does not schedule them by time.
		 */
		hdr = ACF_CAN_HDR_LEN;
		id_off = ACF_CAN_ID_OFF;
	} else {
		hdr = ACF_CAN_BRIEF_HDR_LEN;
		id_off = ACF_CAN_BRIEF_ID_OFF;
	}
	flags = m[ACF_CAN_FLAGS_OFF];
	pad = (flags & ACF_F_PAD_MASK) >> ACF_F_PAD_SHIFT;
	if (mlen < hdr + pad)
		return (ACF_MSG_LENGTH);
	dlen = mlen - hdr - pad;

	memset(&f, 0, sizeof(f));
	f.id = get_be32(m + id_off) & GW_EFF_MASK;
	if ((flags & ACF_F_EFF) != 0)
		f.flags |= GW_F_EFF;
	else if (f.id > GW_SFF_MASK)
		return (ACF_ID);
	if ((flags & ACF_F_FDF) != 0) {
		if (dlen > GW_MAX_DATA || !acf_fd_len_ok((uint8_t)dlen))
			return (ACF_DLEN);
		if ((flags & ACF_F_RTR) != 0)
			return (ACF_FLAGS);
		f.flags |= GW_F_FD;
		if ((flags & ACF_F_BRS) != 0)
			f.flags |= GW_F_BRS;
		if ((flags & ACF_F_ESI) != 0)
			f.flags |= GW_F_ESI;
	} else {
		/*
		 * brs and esi have no meaning in a classic frame, so they are
		 * dropped rather than the frame.
		 */
		if (dlen > GW_MAX_DATA_CLASSIC)
			return (ACF_DLEN);
		if ((flags & ACF_F_RTR) != 0) {
			if (dlen != 0)
				return (ACF_DLEN);
			f.flags |= GW_F_RTR;
		}
	}
	f.len = (uint8_t)dlen;
	memcpy(f.data, m + hdr, dlen);
	if (cb != NULL)
		cb(arg, m[ACF_CAN_BUS_OFF] & ACF_CAN_BUS_ID_MASK, &f);
	return (ACF_OK);
}

/*
 * Decodes one AVTPDU of len bytes at buf (the byte after the EtherType,
 * or after the UDP prefix). Bytes after ntscf_data_length, such as
 * Ethernet padding, are ignored.
 *
 * Fills *info from the NTSCF header if info is not NULL, then calls cb
 * once per valid ACF CAN or ACF CAN Brief message, in order. Messages of
 * other types are skipped and counted in *unknown_types (if not NULL).
 * Stops at the first malformed message: the messages before it have been
 * passed to cb, none after it.
 *
 * Called from the T1S port and the node applications. Returns ACF_OK, or
 * the first error. Never reads outside buf[0..len).
 */
enum acf_err
acf_decode(const uint8_t *buf, size_t len, struct acf_rx_info *info,
    acf_frame_cb_t *cb, void *arg, uint32_t *unknown_types)
{
	const uint8_t *m;
	size_t left, mlen;
	unsigned type, version;
	enum acf_err err;

	if (len < ACF_NTSCF_HDR_LEN)
		return (ACF_SHORT);
	if (buf[0] != ACF_NTSCF_SUBTYPE)
		return (ACF_NOT_NTSCF);
	version = (buf[1] & ACF_NTSCF_VERSION_MASK) >> ACF_NTSCF_VERSION_SHIFT;
	if (version != ACF_NTSCF_VERSION)
		return (ACF_VERSION);
	left = get_be16(buf + 1) & ACF_NTSCF_DATA_LEN_MASK;
	if (left > len - ACF_NTSCF_HDR_LEN)
		return (ACF_LENGTH);
	if (info != NULL) {
		info->sv = (buf[1] & ACF_NTSCF_SV) != 0;
		info->seq = buf[3];
		info->stream_id = get_be64(buf + 4);
	}

	m = buf + ACF_NTSCF_HDR_LEN;
	while (left > 0) {
		/*
		 * Every ACF message is a whole number of quadlets, so a
		 * shorter tail cannot hold even the flag bits of one.
		 */
		if (left < ACF_QUADLET)
			return (ACF_MSG_LENGTH);
		type = get_be16(m) >> ACF_MSG_TYPE_SHIFT;
		mlen = (size_t)(get_be16(m) & ACF_MSG_LEN_MASK) * ACF_QUADLET;
		/* A zero length would never move on to the next message. */
		if (mlen == 0 || mlen > left)
			return (ACF_MSG_LENGTH);
		if (type == ACF_MSG_CAN || type == ACF_MSG_CAN_BRIEF) {
			err = decode_can(m, mlen, type, cb, arg);
			if (err != ACF_OK)
				return (err);
		} else if (unknown_types != NULL)
			(*unknown_types)++;
		m += mlen;
		left -= mlen;
	}
	return (ACF_OK);
}

/*
 * Writes the AVTP over UDP prefix, encapsulation_sequence_num = seq, to
 * buf. The AVTPDU follows at buf + ACF_UDP_PREFIX_LEN. Returns
 * ACF_UDP_PREFIX_LEN.
 */
size_t
acf_udp_wrap(uint32_t seq, uint8_t *buf)
{
	put_be32(buf, seq);
	return (ACF_UDP_PREFIX_LEN);
}

/*
 * Reads the AVTP over UDP prefix from a datagram of len bytes and stores
 * encapsulation_sequence_num in *seq (if not NULL). Returns
 * ACF_UDP_PREFIX_LEN, the offset of the AVTPDU, or 0 if the datagram is
 * shorter than the prefix.
 */
size_t
acf_udp_unwrap(const uint8_t *buf, size_t len, uint32_t *seq)
{
	if (len < ACF_UDP_PREFIX_LEN)
		return (0);
	if (seq != NULL)
		*seq = get_be32(buf);
	return (ACF_UDP_PREFIX_LEN);
}
