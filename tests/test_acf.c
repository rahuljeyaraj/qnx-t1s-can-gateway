/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the IEEE 1722 codec in acf.c: the golden frames encode and
 * decode byte for byte, malformed frames give the expected error, every
 * valid frame survives a round trip, and random and mutated input never
 * makes the decoder read outside its buffer (run under the address
 * sanitizer in CI; each input sits in a buffer of exactly its length).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "acf.h"
#include "acf_vectors.h"
#include "gw_frame.h"
#include "t.h"

/* Ethernet header of V10. */
#define ETH_HDR_LEN 14
#define ETH_MIN_LEN 60 /* without the frame check sequence */
static const uint8_t eth_dst[6] = { 0x91, 0xe0, 0xf0, 0x00, 0x01, 0x00 };
static const uint8_t eth_src[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };

#define SID_DEMO 0x0200000000010001ULL /* MAC 02:00:00:00:00:01, index 1 */
#define SID_V1	 0xaabbccddeeff0001ULL /* V1 to V3 */
#define BUS_ID	 1

#define RX_MAX	 4

/* The frames acf_decode() passed to collect(). */
struct rx {
	size_t n;
	uint8_t bus[RX_MAX];
	struct gw_frame f[RX_MAX];
};

static void
collect(void *arg, uint8_t can_bus_id, const struct gw_frame *f)
{
	struct rx *rx = arg;

	if (rx->n < RX_MAX) {
		rx->bus[rx->n] = can_bus_id;
		rx->f[rx->n] = *f;
	}
	rx->n++;
}

static bool
frame_eq(const struct gw_frame *got, const struct gw_frame *want)
{
	bool ok = true;

	ok &= T_EQ_U32(got->id, want->id);
	ok &= T_EQ_U32(got->flags, want->flags);
	ok &= T_EQ_U32(got->len, want->len);
	if (ok)
		ok &= T_EQ_BYTES(got->data, want->data, want->len);
	return (ok);
}

/*
 * A copy of n bytes in a buffer of exactly n bytes, so that the address
 * sanitizer catches a read past the end.
 */
static uint8_t *
dup_exact(const uint8_t *p, size_t n)
{
	uint8_t *q;

	q = malloc(n > 0 ? n : 1);
	if (q == NULL)
		abort();
	if (n > 0)
		memcpy(q, p, n);
	return (q);
}

static enum acf_err
decode_exact(const uint8_t *p, size_t n, struct acf_rx_info *info,
    struct rx *rx, uint32_t *unknown)
{
	enum acf_err err;
	uint8_t *q;

	q = dup_exact(p, n);
	err = acf_decode(q, n, info, collect, rx, unknown);
	free(q);
	return (err);
}

enum wrap { RAW, UDP, ETH };

/* A golden frame and what it holds. */
struct golden {
	enum t_vec_id vec;
	enum wrap wrap; /* what comes before the AVTPDU */
	bool enc;	/* acf_encode() produces it */
	uint64_t stream_id;
	uint8_t seq;
	uint32_t unknown; /* messages of other types */
	size_t n;	  /* frames in it */
	struct gw_frame f[2];
};

#define UDP_SEQ_V3 5

static const struct golden golden[] = {
	{ T_V1, RAW, true, SID_V1, 0x00, 0, 1,
	    { { 0x123, 2, 0, { 0x01, 0x02 } } } },
	/* ACF CAN, which acf_encode() never sends. */
	{ T_V2, RAW, false, SID_V1, 0x01, 0, 1,
	    { { 0x18daf110, 12, GW_F_EFF | GW_F_FD | GW_F_BRS,
		{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 } } } },
	{ T_V3, UDP, true, SID_V1, 0x00, 0, 1,
	    { { 0x123, 2, 0, { 0x01, 0x02 } } } },
	{ T_V4, RAW, true, SID_DEMO, 0x10, 0, 1,
	    { { 0x120, 2, 0, { 0x02, 0x07 } } } },
	{ T_V5, RAW, true, SID_DEMO, 0x11, 0, 1,
	    { { 0x330, 16, GW_F_FD | GW_F_BRS,
		{ 0x01, 0xf4, 0x02, 0x00, 0x03 } } } },
	/* Two messages: acf_encode() sends one per AVTPDU. */
	{ T_V6, RAW, false, SID_DEMO, 0x12, 0, 2,
	    { { 0x120, 2, 0, { 0x02, 0x07 } },
		{ 0x7f0, 2, 0, { 0x03, 0x01 } } } },
	{ T_V7, RAW, true, SID_DEMO, 0x13, 0, 1,
	    { { 0x055, 1, 0, { 0xaa } } } },
	{ T_V8, RAW, true, SID_DEMO, 0x14, 0, 1,
	    { { 0x1fffffff, 0, GW_F_EFF, { 0 } } } },
	{ T_V9, RAW, true, SID_DEMO, 0x15, 0, 1,
	    { { 0x123, 0, GW_F_RTR, { 0 } } } },
	{ T_V10, ETH, true, SID_DEMO, 0x10, 0, 1,
	    { { 0x120, 2, 0, { 0x02, 0x07 } } } },
	{ T_V11, RAW, false, SID_DEMO, 0x16, 1, 1,
	    { { 0x120, 2, 0, { 0x02, 0x07 } } } },
	/* brs and esi without fdf, which acf_encode() refuses. */
	{ T_V12, RAW, false, SID_DEMO, 0x17, 0, 1,
	    { { 0x123, 2, 0, { 0x01, 0x02 } } } },
};

static size_t
wrap_len(enum wrap w)
{
	switch (w) {
	case UDP:
		return (ACF_UDP_PREFIX_LEN);
	case ETH:
		return (ETH_HDR_LEN);
	default:
		return (0);
	}
}

static void
test_encode_golden(void)
{
	uint8_t buf[ETH_MIN_LEN + ACF_PDU_MAX];
	const struct golden *g;
	const struct t_vec *v;
	struct acf_tx tx;
	size_t i, off, n;

	for (i = 0; i < T_NCASES(golden); i++) {
		g = &golden[i];
		if (!g->enc)
			continue;
		v = &t_vecs[g->vec];
		memset(buf, 0xee, sizeof(buf));
		off = 0;
		if (g->wrap == UDP)
			off = acf_udp_wrap(UDP_SEQ_V3, buf);
		if (g->wrap == ETH) {
			memcpy(buf, eth_dst, sizeof(eth_dst));
			memcpy(buf + 6, eth_src, sizeof(eth_src));
			buf[12] = ACF_ETHERTYPE >> 8;
			buf[13] = ACF_ETHERTYPE & 0xff;
			off = ETH_HDR_LEN;
		}
		tx.stream_id = g->stream_id;
		tx.seq = g->seq;
		tx.can_bus_id = BUS_ID;
		n = acf_encode(&tx, &g->f[0], buf + off, sizeof(buf) - off);
		if (g->wrap == ETH && off + n < ETH_MIN_LEN) {
			memset(buf + off + n, 0, ETH_MIN_LEN - off - n);
			n = ETH_MIN_LEN - off;
		}
		if (!T_EQ_U32(off + n, v->len) ||
		    !T_EQ_BYTES(buf, v->buf, v->len))
			t_diag("%s", v->name);
		/* sequence_num moves on by one per AVTPDU. */
		T_EQ_U32(tx.seq, (uint8_t)(g->seq + 1));
	}
}

static void
test_decode_golden(void)
{
	const struct golden *g;
	const struct t_vec *v;
	struct acf_rx_info info;
	struct rx rx;
	uint32_t unknown;
	size_t i, j, off;
	bool ok;

	for (i = 0; i < T_NCASES(golden); i++) {
		g = &golden[i];
		v = &t_vecs[g->vec];
		off = wrap_len(g->wrap);
		memset(&rx, 0, sizeof(rx));
		memset(&info, 0, sizeof(info));
		unknown = 0;
		/* Includes V10's Ethernet padding after the AVTPDU. */
		ok = T_EQ_U32(decode_exact(v->buf + off, v->len - off, &info,
				  &rx, &unknown),
		    ACF_OK);
		ok &= T_ASSERT(info.sv);
		ok &= T_ASSERT(info.stream_id == g->stream_id);
		ok &= T_EQ_U32(info.seq, g->seq);
		ok &= T_EQ_U32(unknown, g->unknown);
		ok &= T_EQ_U32(rx.n, g->n);
		for (j = 0; j < g->n && j < rx.n; j++) {
			ok &= T_EQ_U32(rx.bus[j], BUS_ID);
			ok &= frame_eq(&rx.f[j], &g->f[j]);
		}
		if (!ok)
			t_diag("%s", v->name);
	}
}

/* NULL info, callback and counter are allowed. */
static void
test_decode_null_args(void)
{
	const struct t_vec *v = &t_vecs[T_V11];

	T_EQ_U32(acf_decode(v->buf, v->len, NULL, NULL, NULL, NULL), ACF_OK);
	v = &t_vecs[T_B3];
	T_EQ_U32(acf_decode(v->buf, v->len, NULL, NULL, NULL, NULL), ACF_ID);
}

/* sv = 0 is reported, and the frames are still decoded. */
static void
test_decode_sv_clear(void)
{
	const struct t_vec *v = &t_vecs[T_V4];
	uint8_t buf[ACF_PDU_MAX];
	struct acf_rx_info info;
	struct rx rx;

	memcpy(buf, v->buf, v->len);
	buf[1] &= ~ACF_NTSCF_SV;
	memset(&rx, 0, sizeof(rx));
	info.sv = true;
	T_EQ_U32(decode_exact(buf, v->len, &info, &rx, NULL), ACF_OK);
	T_ASSERT(!info.sv);
	T_EQ_U32(rx.n, 1);
}

static void
test_decode_malformed(void)
{
	static const struct {
		enum t_vec_id vec;
		enum acf_err err;
		size_t n; /* frames passed before the error */
	} bad[] = {
		{ T_B1, ACF_LENGTH, 0 },
		{ T_B2, ACF_MSG_LENGTH, 0 },
		{ T_B3, ACF_ID, 0 },
		{ T_B4, ACF_DLEN, 0 },
		{ T_B5, ACF_DLEN, 0 },
		{ T_B6, ACF_VERSION, 0 },
		{ T_B7, ACF_SHORT, 0 },
		{ T_B8, ACF_NOT_NTSCF, 0 },
		{ T_B9, ACF_MSG_LENGTH, 0 },
		{ T_B10, ACF_FLAGS, 0 },
		{ T_B11, ACF_DLEN, 0 },
		{ T_B12, ACF_MSG_LENGTH, 0 },
		{ T_B13, ACF_MSG_LENGTH, 0 },
		{ T_B14, ACF_MSG_LENGTH, 0 },
		{ T_B15, ACF_ID, 1 },
	};
	const struct t_vec *v;
	struct rx rx;
	size_t i;
	bool ok;

	for (i = 0; i < T_NCASES(bad); i++) {
		v = &t_vecs[bad[i].vec];
		memset(&rx, 0, sizeof(rx));
		ok = T_EQ_U32(decode_exact(v->buf, v->len, NULL, &rx, NULL),
		    bad[i].err);
		ok &= T_EQ_U32(rx.n, bad[i].n);
		if (!ok)
			t_diag("%s", v->name);
	}
	/* B15: the message before the bad one is passed on. */
	T_EQ_U32(rx.f[0].id, 0x120);
	/* Every length shorter than the NTSCF header. */
	v = &t_vecs[T_V4];
	for (i = 0; i < ACF_NTSCF_HDR_LEN; i++)
		T_EQ_U32(decode_exact(v->buf, i, NULL, &rx, NULL), ACF_SHORT);
}

static struct gw_frame
frame(uint32_t id, uint8_t flags, uint8_t len)
{
	struct gw_frame f;
	size_t i;

	memset(&f, 0, sizeof(f));
	f.id = id;
	f.flags = flags;
	f.len = len;
	for (i = 0; i < len; i++)
		f.data[i] = (uint8_t)(0xa0 + i);
	return (f);
}

static void
test_encode_rejects(void)
{
	static const struct {
		uint32_t id;
		uint8_t flags;
		uint8_t len;
	} bad[] = {
		{ 0x123, 0, 9 },		     /* classic over 8 bytes */
		{ 0x123, 0, GW_MAX_DATA },	     /* classic over 8 bytes */
		{ 0x123, GW_F_FD, 9 },		     /* not a CAN FD length */
		{ 0x123, GW_F_FD, 13 },		     /* not a CAN FD length */
		{ 0x123, GW_F_FD, 63 },		     /* not a CAN FD length */
		{ 0x123, GW_F_FD, GW_MAX_DATA + 1 }, /* too long */
		{ 0x800, 0, 0 },		     /* 11-bit id too large */
		{ GW_EFF_MASK + 1, GW_F_EFF, 0 },    /* 29-bit id too large */
		{ 0x123, GW_F_RTR | GW_F_FD, 0 },    /* CAN FD remote frame */
		{ 0x123, GW_F_RTR, 2 }, /* remote frame with data */
		{ 0x123, GW_F_BRS, 2 }, /* brs without CAN FD */
		{ 0x123, GW_F_ESI, 2 }, /* esi without CAN FD */
		{ 0x123, 0x80, 2 },	/* unknown flag */
	};
	uint8_t buf[ACF_PDU_MAX];
	struct gw_frame f;
	struct acf_tx tx = { SID_DEMO, 7, BUS_ID };
	size_t i, need;

	for (i = 0; i < T_NCASES(bad); i++) {
		f = frame(bad[i].id, bad[i].flags, 0);
		f.len = bad[i].len;
		if (!T_EQ_U32(acf_encode(&tx, &f, buf, sizeof(buf)), 0))
			t_diag("case %zu", i);
	}
	/* can_bus_id must fit its 5 bits. */
	f = frame(0x123, 0, 2);
	tx.can_bus_id = ACF_CAN_BUS_ID_MASK + 1;
	T_EQ_U32(acf_encode(&tx, &f, buf, sizeof(buf)), 0);
	tx.can_bus_id = ACF_CAN_BUS_ID_MASK;
	need = ACF_NTSCF_HDR_LEN + ACF_CAN_BRIEF_HDR_LEN + 4;
	/* One byte short of the AVTPDU, then exactly enough. */
	T_EQ_U32(acf_encode(&tx, &f, buf, need - 1), 0);
	/* A refused frame does not use up a sequence number. */
	T_EQ_U32(tx.seq, 7);
	T_EQ_U32(acf_encode(&tx, &f, buf, need), need);
	T_EQ_U32(tx.seq, 8);
	/* The largest frame fits ACF_PDU_MAX. */
	f = frame(GW_EFF_MASK, GW_F_EFF | GW_F_FD, GW_MAX_DATA);
	T_EQ_U32(acf_encode(&tx, &f, buf, sizeof(buf)), ACF_PDU_MAX);
}

/*
 * The rule acf_encode() should follow, written out independently: a
 * frame CAN or CAN FD can carry.
 */
static bool
expect_valid(uint32_t id, unsigned flags, unsigned len)
{
	if ((flags & GW_F_EFF) == 0 && id > GW_SFF_MASK)
		return (false);
	if ((flags & GW_F_FD) != 0)
		return ((flags & GW_F_RTR) == 0 && len <= GW_MAX_DATA &&
		    acf_fd_len_ok((uint8_t)len));
	if ((flags & (GW_F_BRS | GW_F_ESI)) != 0)
		return (false);
	if ((flags & GW_F_RTR) != 0)
		return (len == 0);
	return (len <= GW_MAX_DATA_CLASSIC);
}

/*
 * Encodes f, checks the size and the pad, decodes the result and checks
 * that f comes back unchanged. Returns true if all checks passed.
 */
static bool
round_trip_one(struct acf_tx *tx, const struct gw_frame *f)
{
	uint8_t buf[ACF_PDU_MAX];
	size_t n, pad;
	struct rx rx;
	bool ok;

	pad = (ACF_QUADLET - (ACF_CAN_BRIEF_HDR_LEN + f->len) % ACF_QUADLET) %
	    ACF_QUADLET;
	n = acf_encode(tx, f, buf, sizeof(buf));
	if (!T_EQ_U32(n,
		ACF_NTSCF_HDR_LEN + ACF_CAN_BRIEF_HDR_LEN + f->len + pad))
		return (false);
	ok = T_EQ_U32(buf[ACF_NTSCF_HDR_LEN + ACF_CAN_FLAGS_OFF] >>
		ACF_F_PAD_SHIFT,
	    pad);
	memset(&rx, 0, sizeof(rx));
	ok &= T_EQ_U32(decode_exact(buf, n, NULL, &rx, NULL), ACF_OK);
	ok &= T_EQ_U32(rx.n, 1);
	if (ok) {
		ok &= T_EQ_U32(rx.bus[0], tx->can_bus_id);
		ok &= frame_eq(&rx.f[0], f);
	}
	return (ok);
}

/*
 * Every payload length 0 to GW_MAX_DATA + 1 with both identifier formats
 * and every flag combination: valid frames come back unchanged with the
 * expected size and pad, and acf_encode() refuses the rest.
 */
static void
test_round_trip(void)
{
	static const uint32_t ids[] = { 0, 0x7ff, 0x0800, GW_EFF_MASK };
	uint8_t buf[ACF_PDU_MAX];
	struct gw_frame f;
	struct acf_tx tx = { SID_DEMO, 0, ACF_CAN_BUS_ID_MASK };
	size_t i, ok_count = 0;
	unsigned flags, len;
	bool ok;

	for (i = 0; i < T_NCASES(ids); i++) {
		for (flags = 0; flags <= GW_F_ALL; flags++) {
			for (len = 0; len <= GW_MAX_DATA + 1; len++) {
				f = frame(ids[i], (uint8_t)flags, 0);
				f.len = (uint8_t)len;
				memset(f.data, (int)len, sizeof(f.data));
				if (expect_valid(ids[i], flags, len)) {
					ok_count++;
					ok = round_trip_one(&tx, &f);
				} else
					ok = T_EQ_U32(acf_encode(&tx, &f, buf,
							  sizeof(buf)),
					    0);
				if (!ok)
					t_diag("id 0x%x flags 0x%x len %u",
					    (unsigned)ids[i], flags, len);
			}
		}
	}
	/*
	 * Per identifier: classic 9 lengths, FD 16 lengths times 4 brs/esi
	 * combinations, and one remote frame; each with and without eff,
	 * except that 0x800 and up need eff.
	 */
	T_EQ_U32(ok_count, (9 + 16 * 4 + 1) * (2 + 2 + 1 + 1));
}

static void
test_fd_len_ok(void)
{
	static const uint8_t fd_lens[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16,
		20, 24, 32, 48, 64 };
	unsigned len;
	size_t i;
	bool want;

	for (len = 0; len <= UINT8_MAX; len++) {
		want = false;
		for (i = 0; i < sizeof(fd_lens); i++)
			want |= fd_lens[i] == len;
		if (!T_EQ_U32(acf_fd_len_ok((uint8_t)len), want))
			t_diag("len %u", len);
	}
}

static void
test_seq_wraps(void)
{
	uint8_t buf[ACF_PDU_MAX];
	struct gw_frame f = frame(0x123, 0, 0);
	struct acf_tx tx = { SID_DEMO, UINT8_MAX, BUS_ID };

	T_ASSERT(acf_encode(&tx, &f, buf, sizeof(buf)) != 0);
	T_EQ_U32(buf[3], UINT8_MAX);
	T_EQ_U32(tx.seq, 0);
	T_ASSERT(acf_encode(&tx, &f, buf, sizeof(buf)) != 0);
	T_EQ_U32(buf[3], 0);
}

static void
test_udp_prefix(void)
{
	static const uint8_t want[] = { 0x01, 0x02, 0x03, 0x04 };
	const struct t_vec *v = &t_vecs[T_V3];
	uint8_t buf[ACF_UDP_PREFIX_LEN];
	uint32_t seq = 0;

	T_EQ_U32(acf_udp_wrap(0x01020304, buf), ACF_UDP_PREFIX_LEN);
	T_EQ_BYTES(buf, want, sizeof(want));
	T_EQ_U32(acf_udp_unwrap(v->buf, v->len, &seq), ACF_UDP_PREFIX_LEN);
	T_EQ_U32(seq, UDP_SEQ_V3);
	T_EQ_U32(acf_udp_unwrap(v->buf, ACF_UDP_PREFIX_LEN - 1, &seq), 0);
	T_EQ_U32(acf_udp_unwrap(v->buf, v->len, NULL), ACF_UDP_PREFIX_LEN);
}

/* A small fixed-seed generator (xorshift32), so every run is the same. */
static uint32_t
rnd(uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return (*s);
}

/*
 * Checks a frame the decoder passed on: it must be one acf_encode()
 * accepts, and come back unchanged.
 */
static void
fuzz_check(void *arg, uint8_t can_bus_id, const struct gw_frame *f)
{
	uint8_t buf[ACF_PDU_MAX];
	struct acf_tx tx = { SID_DEMO, 0, can_bus_id };
	struct rx rx;
	size_t n;
	bool *ok = arg;

	*ok &= can_bus_id <= ACF_CAN_BUS_ID_MASK;
	n = acf_encode(&tx, f, buf, sizeof(buf));
	*ok &= n != 0;
	if (n == 0)
		return;
	memset(&rx, 0, sizeof(rx));
	*ok &= acf_decode(buf, n, NULL, collect, &rx, NULL) == ACF_OK;
	*ok &= rx.n == 1 && rx.f[0].id == f->id && rx.f[0].len == f->len &&
	    rx.f[0].flags == f->flags &&
	    memcmp(rx.f[0].data, f->data, f->len) == 0;
}

#define FUZZ_SEED   0x1722acfU
#define FUZZ_RUNS   200000
#define FUZZ_MAXLEN 128

/*
 * Feeds the decoder random bytes and golden frames with random changes.
 * Under the address sanitizer, a read past an input fails the run; the
 * frames it passes on must be valid.
 */
static void
test_fuzz(void)
{
	/* The golden frames that hold only an AVTPDU. */
	static const enum t_vec_id pdus[] = { T_V1, T_V2, T_V4, T_V5, T_V6,
		T_V7, T_V8, T_V9, T_V11, T_V12 };
	uint8_t in[FUZZ_MAXLEN];
	struct acf_rx_info info;
	const struct t_vec *v;
	uint32_t s = FUZZ_SEED, unknown, r;
	size_t i, k, len, nflip, decoded = 0;
	enum acf_err err;
	uint8_t *q;
	bool ok = true;

	for (i = 0; i < FUZZ_RUNS; i++) {
		r = rnd(&s);
		if (r % 4 == 0) {
			/*
			 * Random messages behind an NTSCF version 0 header
			 * whose ntscf_data_length mostly fits.
			 */
			len = rnd(&s) % FUZZ_MAXLEN;
			for (k = 0; k < len; k++)
				in[k] = (uint8_t)rnd(&s);
			if (len >= ACF_NTSCF_HDR_LEN) {
				in[0] = ACF_NTSCF_SUBTYPE;
				in[1] &= ~ACF_NTSCF_VERSION_MASK;
				if (rnd(&s) % 4 != 0) {
					in[1] &= ~(ACF_NTSCF_DATA_LEN_MASK >>
					    ACF_NTSCF_DATA_LEN_SHIFT);
					in[2] = (uint8_t)(len -
					    ACF_NTSCF_HDR_LEN);
				}
			}
		} else {
			/*
			 * A valid AVTPDU with a few bits changed, cut short
			 * or extended.
			 */
			v = &t_vecs[pdus[rnd(&s) % T_NCASES(pdus)]];
			memcpy(in, v->buf, v->len);
			len = v->len;
			switch (rnd(&s) % 3) {
			case 0:
				len = rnd(&s) % (len + 1);
				break;
			case 1:
				while (len < FUZZ_MAXLEN && rnd(&s) % 4 != 0)
					in[len++] = (uint8_t)rnd(&s);
				break;
			default:
				break;
			}
			nflip = 1 + rnd(&s) % 4;
			for (k = 0; k < nflip && len > 0; k++)
				in[rnd(&s) % len] ^= (uint8_t)(1U
				    << (rnd(&s) % 8));
		}
		q = dup_exact(in, len);
		unknown = 0;
		err = acf_decode(q, len, &info, fuzz_check, &ok, &unknown);
		free(q);
		ok &= err < ACF_N;
		decoded += err == ACF_OK;
	}
	T_ASSERT(ok);
	/* The mutations must not all be rejected early. */
	if (!T_ASSERT(decoded > FUZZ_RUNS / 10))
		t_diag("%zu of %d decoded", decoded, FUZZ_RUNS);
}

static const struct t_case cases[] = {
	T_CASE(test_encode_golden),
	T_CASE(test_decode_golden),
	T_CASE(test_decode_null_args),
	T_CASE(test_decode_sv_clear),
	T_CASE(test_decode_malformed),
	T_CASE(test_encode_rejects),
	T_CASE(test_round_trip),
	T_CASE(test_fd_len_ok),
	T_CASE(test_seq_wraps),
	T_CASE(test_udp_prefix),
	T_CASE(test_fuzz),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
