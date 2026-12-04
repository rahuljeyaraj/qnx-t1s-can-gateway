/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the body node's portable code: its frames
 * (nodes/body/src/body.c), the arithmetic of its outputs
 * (nodes/body/src/body_out.c) and its Ethernet frames
 * (nodes/body/src/body_eth.c), including the example packet of
 * docs/wire-format.md.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "acf.h"
#include "body.h"
#include "body_eth.h"
#include "body_out.h"
#include "gw_frame.h"
#include "t.h"

static const struct body_cfg cfg = {
	.light_timeout_ms = 1000,
	.speed_timeout_ms = 1000,
	.gw_timeout_ms = 1000,
	.status_ms = 200,
};

static const struct body_shown shown0 = { 0, 0 };

static const uint8_t dst_mac[BODY_ETH_ADDR_LEN] = { 0x91, 0xe0, 0xf0, 0x00,
	0x01, 0x00 };
static const uint8_t node_mac[BODY_ETH_ADDR_LEN] = { 0x02, 0x00, 0x00, 0x00,
	0x00, 0x02 };
static const uint8_t gw_mac[BODY_ETH_ADDR_LEN] = { 0x02, 0x00, 0x00, 0x00, 0x00,
	0x01 };

static struct gw_frame
frame(uint32_t id, uint8_t len)
{
	struct gw_frame f;

	memset(&f, 0, sizeof(f));
	f.id = id;
	f.len = len;
	return (f);
}

static struct gw_frame
light(uint8_t r, uint8_t g, uint8_t b, uint8_t bright, uint8_t hazard)
{
	struct gw_frame f = frame(BODY_ID_LIGHT, BODY_LIGHT_LEN);

	f.data[BODY_LIGHT_R] = r;
	f.data[BODY_LIGHT_G] = g;
	f.data[BODY_LIGHT_B] = b;
	f.data[BODY_LIGHT_BRIGHT] = bright;
	f.data[BODY_LIGHT_HAZARD] = hazard;
	f.data[5] = 7;
	return (f);
}

static struct gw_frame
vent(uint8_t pct)
{
	struct gw_frame f = frame(BODY_ID_VENT, BODY_VENT_LEN);

	f.data[BODY_VENT_PCT] = pct;
	return (f);
}

/* CHASSIS_SPEED as the CAN FD node sends it: 16 bytes, FD with BRS. */
static struct gw_frame
speed(uint16_t dkmh)
{
	struct gw_frame f = frame(BODY_ID_SPEED, BODY_SPEED_LEN);

	f.flags = GW_F_FD | GW_F_BRS;
	f.data[0] = (uint8_t)(dkmh >> 8);
	f.data[1] = (uint8_t)dkmh;
	f.data[2] = 0xff; /* encoder count, not used */
	f.data[3] = 0xfe;
	f.data[4] = 42; /* counter */
	return (f);
}

static enum body_rx
rx(struct body *b, struct gw_frame f, uint32_t now)
{
	return (body_rx(b, &f, now));
}

static void
test_starts_dark(void)
{
	struct body b;
	struct gw_frame f;
	static const uint8_t zero[BODY_STATUS_LEN] = { 0 };

	body_init(&b, &cfg, 1000);
	T_ASSERT(!body_light_fresh(&b, 1000));
	T_ASSERT(!body_speed_fresh(&b, 1000));
	T_ASSERT(!body_gw_fresh(&b, 1000));

	/* The first BODY_STATUS goes out at once. */
	T_ASSERT(body_status(&b, 1000, &shown0, &f));
	T_EQ_U32(f.id, BODY_ID_STATUS);
	T_EQ_U32(f.flags, 0);
	T_EQ_U32(f.len, BODY_STATUS_LEN);
	T_EQ_BYTES(f.data, zero, BODY_STATUS_LEN);
}

static void
test_light_cmd(void)
{
	struct body b;
	struct gw_frame f;

	body_init(&b, &cfg, 0);
	T_EQ_U32(rx(&b, light(10, 20, 255, 80, 1), 5), BODY_RX_LIGHT);
	T_EQ_U32(b.light.r, 10);
	T_EQ_U32(b.light.g, 20);
	T_EQ_U32(b.light.b, 255);
	T_EQ_U32(b.light.bright, 80);
	T_ASSERT(b.light.hazard);
	T_EQ_U32(b.st.light, 1);
	T_ASSERT(body_light_fresh(&b, 5));

	T_ASSERT(body_status(&b, 5, &shown0, &f));
	T_EQ_U32(f.data[BODY_STATUS_R], 10);
	T_EQ_U32(f.data[BODY_STATUS_G], 20);
	T_EQ_U32(f.data[BODY_STATUS_B], 255);
	T_EQ_U32(f.data[BODY_STATUS_BRIGHT], 80);
	T_EQ_U32(f.data[BODY_STATUS_HAZARD], 1);

	/* Hazard off again. */
	T_EQ_U32(rx(&b, light(10, 20, 255, 80, 0), 10), BODY_RX_LIGHT);
	T_ASSERT(!b.light.hazard);
}

static void
test_light_lost_keeps_state(void)
{
	struct body b;

	body_init(&b, &cfg, 0);
	rx(&b, light(0, 0, 255, 100, 1), 100);
	T_ASSERT(body_light_fresh(&b, 100 + 999));
	T_ASSERT(!body_light_fresh(&b, 100 + 1000));
	/* Lost, but the colour, brightness and hazard stay. */
	T_EQ_U32(b.light.b, 255);
	T_EQ_U32(b.light.bright, 100);
	T_ASSERT(b.light.hazard);
}

static void
test_light_malformed(void)
{
	struct body b;
	struct gw_frame f;

	body_init(&b, &cfg, 0);
	rx(&b, light(1, 2, 3, 50, 0), 0);

	f = light(9, 9, 9, 101, 0);
	T_EQ_U32(body_rx(&b, &f, 1), BODY_RX_BAD);
	f = light(9, 9, 9, 50, 2);
	T_EQ_U32(body_rx(&b, &f, 1), BODY_RX_BAD);
	f = light(9, 9, 9, 50, 0);
	f.len = BODY_LIGHT_LEN - 1;
	T_EQ_U32(body_rx(&b, &f, 1), BODY_RX_BAD);
	f = light(9, 9, 9, 50, 0);
	f.flags = GW_F_RTR;
	T_EQ_U32(body_rx(&b, &f, 1), BODY_RX_BAD);
	T_EQ_U32(b.st.bad, 4);
	/* Nothing changed. */
	T_EQ_U32(b.light.r, 1);
	T_EQ_U32(b.light.bright, 50);

	/* Longer frames are accepted, the extra bytes ignored. */
	f = light(9, 9, 9, 50, 0);
	f.len = 8;
	T_EQ_U32(body_rx(&b, &f, 2), BODY_RX_LIGHT);
	T_EQ_U32(b.light.r, 9);
}

static void
test_vent_cmd(void)
{
	struct body b;

	body_init(&b, &cfg, 0);
	T_EQ_U32(rx(&b, vent(100), 0), BODY_RX_VENT);
	T_EQ_U32(b.vent_pct, 100);
	T_EQ_U32(rx(&b, vent(0), 0), BODY_RX_VENT);
	T_EQ_U32(b.vent_pct, 0);
	T_EQ_U32(rx(&b, vent(101), 0), BODY_RX_BAD);
	T_EQ_U32(b.vent_pct, 0);
	T_EQ_U32(b.st.vent, 2);
}

static void
test_speed(void)
{
	struct body b;
	struct gw_frame f;

	body_init(&b, &cfg, 0);
	T_EQ_U32(rx(&b, speed(400), 50), BODY_RX_SPEED);
	T_EQ_U32(b.speed_dkmh, 400);
	T_ASSERT(body_speed_fresh(&b, 50 + 999));
	T_ASSERT(!body_speed_fresh(&b, 50 + 1000));
	/* Lost: the speed stays, so the needle stays. */
	T_EQ_U32(b.speed_dkmh, 400);

	/* Past the top of the dial: the top. */
	T_EQ_U32(rx(&b, speed(0xffff), 60), BODY_RX_SPEED);
	T_EQ_U32(b.speed_dkmh, BODY_SPEED_MAX_DKMH);
	T_EQ_U32(b.st.speed_cut, 1);

	/* Shorter than the catalogue's 16 bytes: refused. */
	f = speed(100);
	f.len = 8;
	T_EQ_U32(body_rx(&b, &f, 70), BODY_RX_BAD);
	T_EQ_U32(b.speed_dkmh, BODY_SPEED_MAX_DKMH);
}

static void
test_gw_status_and_other(void)
{
	struct body b;
	struct gw_frame f;

	body_init(&b, &cfg, 0);
	f = frame(BODY_ID_GW_STATUS, BODY_GW_STATUS_LEN);
	f.data[0] = BODY_GW_CAN_UP | BODY_GW_T1S_UP;
	T_EQ_U32(body_rx(&b, &f, 10), BODY_RX_GW_STATUS);
	T_EQ_U32(b.gw_flags, BODY_GW_CAN_UP | BODY_GW_T1S_UP);
	T_ASSERT(body_gw_fresh(&b, 10));
	f.len = 1;
	T_EQ_U32(body_rx(&b, &f, 10), BODY_RX_BAD);

	/* Not ours: other identifiers and 29-bit ones. */
	f = frame(0x320, 4);
	T_EQ_U32(body_rx(&b, &f, 10), BODY_RX_OTHER);
	f = light(1, 1, 1, 1, 0);
	f.flags = GW_F_EFF;
	T_EQ_U32(body_rx(&b, &f, 10), BODY_RX_OTHER);
	T_EQ_U32(b.st.other, 2);
	T_EQ_U32(b.light_seen, false);
}

static void
test_status_timing(void)
{
	struct body b;
	struct gw_frame f;
	struct body_shown sh = { 100, 40 };
	uint32_t t;

	body_init(&b, &cfg, 0);
	T_ASSERT(body_status(&b, 0, &sh, &f));
	T_EQ_U32(f.data[BODY_STATUS_VENT], 100);
	T_EQ_U32(f.data[BODY_STATUS_SPEED], 40);
	T_EQ_U32(f.data[BODY_STATUS_COUNTER], 0);
	T_ASSERT(!body_status(&b, 199, &sh, &f));
	T_ASSERT(body_status(&b, 200, &sh, &f));
	T_EQ_U32(f.data[BODY_STATUS_COUNTER], 1);

	/* A late tick does not move the period on. */
	T_ASSERT(body_status(&b, 410, &sh, &f));
	T_ASSERT(!body_status(&b, 599, &sh, &f));
	T_ASSERT(body_status(&b, 600, &sh, &f));

	/* A whole period behind: start again from now. */
	T_ASSERT(body_status(&b, 1500, &sh, &f));
	T_ASSERT(!body_status(&b, 1699, &sh, &f));
	T_ASSERT(body_status(&b, 1700, &sh, &f));

	/* The counter wraps from 255 to 0. */
	b.status_counter = 255;
	T_ASSERT(body_status(&b, 1900, &sh, &f));
	T_EQ_U32(f.data[BODY_STATUS_COUNTER], 255);
	T_ASSERT(body_status(&b, 2100, &sh, &f));
	T_EQ_U32(f.data[BODY_STATUS_COUNTER], 0);

	/* Values out of range are reported at the top of the range. */
	sh.vent_pct = 200;
	sh.speed_kmh = 200;
	T_ASSERT(body_status(&b, 2300, &sh, &f));
	T_EQ_U32(f.data[BODY_STATUS_VENT], 100);
	T_EQ_U32(f.data[BODY_STATUS_SPEED], 120);

	/* A clock that wraps. */
	body_init(&b, &cfg, UINT32_MAX - 100);
	t = UINT32_MAX - 100;
	T_ASSERT(body_status(&b, t, &sh, &f));
	T_ASSERT(!body_status(&b, t + 199, &sh, &f));
	T_ASSERT(body_status(&b, t + 200, &sh, &f));
	rx(&b, light(1, 1, 1, 1, 0), t);
	T_ASSERT(body_light_fresh(&b, t + 999));
	T_ASSERT(!body_light_fresh(&b, t + 1000));
}

static void
test_px_render(void)
{
	struct body_light l = { 255, 128, 0, 50, false };
	struct body_px px[BODY_PX_N];
	size_t i;

	body_px_render(&l, px);
	for (i = 0; i < BODY_PX_DOME; i++) {
		T_EQ_U32(px[i].r, 127);
		T_EQ_U32(px[i].g, 64);
		T_EQ_U32(px[i].b, 0);
	}
	for (i = BODY_PX_DOME; i < BODY_PX_N; i++)
		T_EQ_U32(px[i].r + px[i].g + px[i].b, 0);

	/* Hazard: both rings amber, whatever the brightness. */
	l.hazard = true;
	l.bright = 0;
	body_px_render(&l, px);
	T_EQ_U32(px[0].r, 0);
	T_EQ_U32(px[BODY_PX_LEFT].r, BODY_AMBER_R);
	T_EQ_U32(px[BODY_PX_LEFT].g, BODY_AMBER_G);
	T_EQ_U32(px[BODY_PX_RIGHT + BODY_PX_RING - 1].r, BODY_AMBER_R);
	T_EQ_U32(BODY_PX_N, 32);
}

static void
test_px_cap(void)
{
	static const struct body_px_cfg c = { 200, 20 };
	struct body_light l = { 255, 255, 255, 100, true };
	struct body_px px[BODY_PX_N], one[BODY_PX_N];

	/* Full white dome and amber rings: far above 200 mA. */
	body_px_render(&l, px);
	T_ASSERT(body_px_ma(px, BODY_PX_N, &c) > 1000);
	body_px_cap(px, BODY_PX_N, &c);
	T_ASSERT(body_px_ma(px, BODY_PX_N, &c) <= 200);
	T_ASSERT(body_px_ma(px, BODY_PX_N, &c) >= 190);
	/* Same scale on every pixel: amber keeps more red than green. */
	T_ASSERT(px[BODY_PX_LEFT].r > px[BODY_PX_LEFT].g);
	T_EQ_U32(px[0].r, px[0].g);

	/* A frame within the limit is left alone. */
	memset(one, 0, sizeof(one));
	one[3].r = 255;
	one[3].g = 255;
	one[3].b = 255;
	body_px_cap(one, BODY_PX_N, &c);
	T_EQ_U32(one[3].r, 255);
	T_EQ_U32(body_px_ma(one, BODY_PX_N, &c), 60);
}

static void
test_needle_map(void)
{
	/* 240 degrees at 3200 steps a turn. */
	const uint32_t full = 2133;

	T_EQ_U32(body_needle_steps(0, full), 0);
	T_EQ_U32(body_needle_steps(1200, full), full);
	T_EQ_U32(body_needle_steps(600, full), 1067);
	T_EQ_U32(body_needle_steps(5000, full), full);
	T_EQ_U32(body_needle_kmh(0, full), 0);
	T_EQ_U32(body_needle_kmh(-5, full), 0);
	T_EQ_U32(body_needle_kmh(1067, full), 60);
	T_EQ_U32(body_needle_kmh(full, full), 120);
	T_EQ_U32(body_needle_kmh(full + 100, full), 120);
	T_EQ_U32(body_needle_kmh(body_needle_steps(400, full), full), 40);
}

/* Runs the needle until it rests; returns the ticks it took. */
static unsigned
needle_run(struct body_needle *n, int32_t vmax, unsigned limit)
{
	int32_t v, last = n->v, a;
	unsigned ticks = 0;

	while (ticks < limit) {
		v = body_needle_tick(n);
		T_ASSERT(v <= vmax && v >= -vmax);
		a = v - last;
		/* Speeding up never jumps by more than accel. */
		if ((v > 0 && last >= 0 && v > last) ||
		    (v < 0 && last <= 0 && v < last))
			T_ASSERT((a < 0 ? -a : a) <= n->accel);
		last = v;
		ticks++;
		if (v == 0 && n->v == 0 && n->pos == n->target)
			break;
	}
	return (ticks);
}

static void
test_needle_profile(void)
{
	struct body_needle n;
	unsigned ticks;

	body_needle_init(&n, 40, 2);
	T_EQ_U32(body_needle_tick(&n), 0);

	/* Up the whole dial: on the target, at rest, never past it. */
	n.target = 2133;
	ticks = needle_run(&n, 40, 1000);
	T_EQ_U32(n.pos, 2133);
	T_EQ_U32(n.v, 0);
	T_ASSERT(ticks < 100);

	/* A one-step move. */
	n.target = 2134;
	T_EQ_U32(body_needle_tick(&n), 1);
	T_EQ_U32(n.pos, 2134);
	T_EQ_U32(n.v, 0);

	/* Back to zero. */
	n.target = 0;
	needle_run(&n, 40, 1000);
	T_EQ_U32(n.pos, 0);
}

static void
test_needle_reverse(void)
{
	struct body_needle n;
	int32_t v, i;

	body_needle_init(&n, 40, 2);
	n.target = 2000;
	for (i = 0; i < 30; i++)
		body_needle_tick(&n);
	T_EQ_U32(n.v, 40);
	/* A new target behind it: it slows down first, then turns. */
	n.target = 100;
	v = body_needle_tick(&n);
	T_EQ_U32(v, 38);
	needle_run(&n, 40, 1000);
	T_EQ_U32(n.pos, 100);
	T_EQ_U32(n.v, 0);
}

static void
test_vent(void)
{
	struct body_vent v;
	int i;

	T_EQ_U32(body_vent_ddeg(0, 450, 1350), 450);
	T_EQ_U32(body_vent_ddeg(100, 450, 1350), 1350);
	T_EQ_U32(body_vent_ddeg(50, 450, 1350), 900);
	T_EQ_U32(body_vent_ddeg(50, 1350, 450), 900);
	T_EQ_U32(body_vent_pct(450, 450, 1350), 0);
	T_EQ_U32(body_vent_pct(1350, 450, 1350), 100);
	T_EQ_U32(body_vent_pct(900, 1350, 450), 50);
	T_EQ_U32(body_vent_pct(0, 450, 1350), 0);
	T_EQ_U32(body_vent_pct(1800, 450, 1350), 100);

	/* 90 degrees a second at 20 ms ticks: 18 tenths a tick, 50 ticks. */
	v.pos = 450;
	v.target = 1350;
	v.step = 18;
	for (i = 0; i < 49; i++)
		body_vent_tick(&v);
	T_ASSERT(v.pos < 1350);
	body_vent_tick(&v);
	T_EQ_U32(v.pos, 1350);
	body_vent_tick(&v);
	T_EQ_U32(v.pos, 1350);
	v.target = 1340;
	body_vent_tick(&v);
	T_EQ_U32(v.pos, 1340);

	T_EQ_U32(body_servo_us(0, 500, 2500), 500);
	T_EQ_U32(body_servo_us(900, 500, 2500), 1500);
	T_EQ_U32(body_servo_us(1800, 500, 2500), 2500);
	T_EQ_U32(body_servo_us(-10, 500, 2500), 500);
	T_EQ_U32(body_servo_us(5000, 500, 2500), 2500);
	T_EQ_U32(body_servo_us(0, 2500, 500), 2500);
	T_EQ_U32(body_servo_us(1800, 2500, 500), 500);
}

/* body_eth_decode() callback: keeps the frames it is given. */
struct got {
	struct gw_frame f[4];
	unsigned n;
};

static void
got_frame(void *arg, const struct gw_frame *f)
{
	struct got *g = arg;

	if (g->n < 4)
		g->f[g->n] = *f;
	g->n++;
}

/*
 * The example of docs/wire-format.md: a classic frame with identifier
 * 0x120 and data 02 07, sent by 02:00:00:00:00:01 with sequence number
 * 0x10, as a 60-byte Ethernet frame.
 */
static const uint8_t wire_example[BODY_ETH_MIN_LEN] = {
	0x91, 0xe0, 0xf0, 0x00, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x01,
	0x22, 0xf0,					/* Ethernet */
	0x82, 0x80, 0x0c, 0x10,				/* NTSCF */
	0x02, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, /* stream_id */
	0x04, 0x03, 0x80, 0x01, /* ACF CAN Brief, pad 2, bus 1 */
	0x00, 0x00, 0x01, 0x20, /* identifier */
	0x02, 0x07, 0x00, 0x00, /* data and pad */
	/* Ethernet padding to 60 bytes: the rest is zero. */
};

static void
test_wire_example(void)
{
	struct body_eth node, gw;
	struct gw_frame f;
	struct got g;
	uint8_t buf[BODY_ETH_MAX_LEN];
	size_t n;

	/* The node decodes it. */
	body_eth_init(&node, dst_mac, node_mac, 1);
	memset(&g, 0, sizeof(g));
	T_EQ_U32(body_eth_decode(&node, wire_example, sizeof(wire_example),
		     got_frame, &g, NULL),
	    BODY_ETH_OK);
	T_EQ_U32(g.n, 1);
	T_EQ_U32(g.f[0].id, 0x120);
	T_EQ_U32(g.f[0].len, 2);
	T_EQ_U32(g.f[0].flags, 0);
	T_EQ_U32(g.f[0].data[0], 0x02);
	T_EQ_U32(g.f[0].data[1], 0x07);

	/* And builds the same bytes from the same sender and frame. */
	body_eth_init(&gw, dst_mac, gw_mac, 1);
	gw.tx.seq = 0x10;
	f = frame(0x120, 2);
	f.data[0] = 0x02;
	f.data[1] = 0x07;
	n = body_eth_encode(&gw, &f, buf, sizeof(buf));
	T_EQ_U32(n, sizeof(wire_example));
	T_EQ_BYTES(buf, wire_example, sizeof(wire_example));
}

static void
test_eth_status(void)
{
	static const uint8_t want[] = {		    /* Ethernet header */
		0x91, 0xe0, 0xf0, 0x00, 0x01, 0x00, /* destination */
		0x02, 0x00, 0x00, 0x00, 0x00, 0x02, /* source */
		0x22, 0xf0,			    /* EtherType */
		/* NTSCF: subtype, sv + version + length 16, sequence */
		0x82, 0x80, 0x10, 0x00,
		/* stream_id: source address, index 1 */
		0x02, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x01,
		/* ACF CAN Brief, 4 quadlets; no pad, no flags, bus 1; 0x130 */
		0x04, 0x04, 0x00, 0x01, 0x00, 0x00, 0x01, 0x30,
		/* BODY_STATUS: blue at 80, hazard, vent 100, 40 km/h, 0 */
		0x00, 0x00, 0xff, 0x50, 0x01, 0x64, 0x28, 0x00
	};
	struct body_shown sh = { 100, 40 };
	struct body_eth e;
	struct body b;
	struct gw_frame f;
	uint8_t buf[BODY_ETH_MAX_LEN];
	uint8_t zero[BODY_ETH_MIN_LEN] = { 0 };
	size_t n;

	body_init(&b, &cfg, 0);
	rx(&b, light(0, 0, 255, 80, 1), 0);
	T_ASSERT(body_status(&b, 0, &sh, &f));
	body_eth_init(&e, dst_mac, node_mac, 1);
	n = body_eth_encode(&e, &f, buf, sizeof(buf));
	T_EQ_U32(n, BODY_ETH_MIN_LEN);
	T_EQ_BYTES(buf, want, sizeof(want));
	T_EQ_BYTES(buf + sizeof(want), zero, BODY_ETH_MIN_LEN - sizeof(want));
	/* The sequence number moves on. */
	n = body_eth_encode(&e, &f, buf, sizeof(buf));
	T_EQ_U32(buf[BODY_ETH_HDR_LEN + 3], 1);

	/* Too small a buffer, or a frame CAN cannot carry. */
	T_EQ_U32(body_eth_encode(&e, &f, buf, BODY_ETH_MAX_LEN - 1), 0);
	f.len = 9;
	T_EQ_U32(body_eth_encode(&e, &f, buf, sizeof(buf)), 0);
}

static void
test_eth_round_trip(void)
{
	struct body_eth node, gw;
	struct gw_frame f;
	struct got g;
	struct body b;
	uint8_t buf[BODY_ETH_MAX_LEN];
	uint32_t other = 0;
	size_t n;

	/* The gateway's side, built the same way, routes CHASSIS_SPEED. */
	body_eth_init(&node, dst_mac, node_mac, 1);
	body_eth_init(&gw, dst_mac, gw_mac, 1);
	f = speed(400);
	n = body_eth_encode(&gw, &f, buf, sizeof(buf));
	T_ASSERT(n != 0);

	memset(&g, 0, sizeof(g));
	T_EQ_U32(body_eth_decode(&node, buf, n, got_frame, &g, &other),
	    BODY_ETH_OK);
	T_EQ_U32(g.n, 1);
	T_EQ_U32(g.f[0].id, BODY_ID_SPEED);
	T_EQ_U32(g.f[0].len, BODY_SPEED_LEN);
	T_EQ_U32(g.f[0].flags, GW_F_FD | GW_F_BRS);
	T_EQ_BYTES(g.f[0].data, f.data, BODY_SPEED_LEN);

	body_init(&b, &cfg, 0);
	T_EQ_U32(body_rx(&b, &g.f[0], 0), BODY_RX_SPEED);
	T_EQ_U32(b.speed_dkmh, 400);

	/* Another bus ID is skipped and counted. */
	gw.tx.can_bus_id = 2;
	n = body_eth_encode(&gw, &f, buf, sizeof(buf));
	memset(&g, 0, sizeof(g));
	T_EQ_U32(body_eth_decode(&node, buf, n, got_frame, &g, &other),
	    BODY_ETH_OK);
	T_EQ_U32(g.n, 0);
	T_EQ_U32(other, 1);
}

static void
test_eth_decode_errors(void)
{
	struct body_eth node, gw;
	struct gw_frame f;
	struct got g;
	uint8_t buf[BODY_ETH_MAX_LEN];
	size_t n, len;

	body_eth_init(&node, dst_mac, node_mac, 1);
	body_eth_init(&gw, dst_mac, gw_mac, 1);
	f = vent(0);
	n = body_eth_encode(&gw, &f, buf, sizeof(buf));
	memset(&g, 0, sizeof(g));

	T_EQ_U32(body_eth_decode(&node, buf, BODY_ETH_HDR_LEN - 1, got_frame,
		     &g, NULL),
	    BODY_ETH_SHORT);
	/* The header alone is no NTSCF packet. */
	T_EQ_U32(body_eth_decode(&node, buf, BODY_ETH_HDR_LEN, got_frame, &g,
		     NULL),
	    BODY_ETH_ACF);
	/* Every shorter length is refused without reading past it. */
	for (len = BODY_ETH_HDR_LEN; len < BODY_ETH_HDR_LEN + 12 + 8 + 4; len++)
		T_EQ_U32(body_eth_decode(&node, buf, len, got_frame, &g, NULL),
		    BODY_ETH_ACF);
	T_EQ_U32(g.n, 0);

	buf[BODY_ETH_TYPE_OFF + 1] = 0x00;
	T_EQ_U32(body_eth_decode(&node, buf, n, got_frame, &g, NULL),
	    BODY_ETH_TYPE);
	buf[BODY_ETH_TYPE_OFF + 1] = 0xf0;

	/* Our own address as the source: ours, not the gateway's. */
	n = body_eth_encode(&node, &f, buf, sizeof(buf));
	T_EQ_U32(body_eth_decode(&node, buf, n, got_frame, &g, NULL),
	    BODY_ETH_SELF);
	T_EQ_U32(g.n, 0);
}

static void
test_parse_mac(void)
{
	static const uint8_t want[] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0xaf };
	uint8_t mac[BODY_ETH_ADDR_LEN];
	uint8_t keep[BODY_ETH_ADDR_LEN];

	T_ASSERT(body_parse_mac("02:00:00:00:00:af", mac));
	T_EQ_BYTES(mac, want, sizeof(want));
	T_ASSERT(body_parse_mac("02:00:00:00:00:AF", mac));
	T_EQ_BYTES(mac, want, sizeof(want));
	T_ASSERT(body_parse_mac("91:E0:F0:00:01:00", mac));
	T_EQ_BYTES(mac, dst_mac, sizeof(dst_mac));

	memcpy(keep, mac, sizeof(mac));
	T_ASSERT(!body_parse_mac("", mac));
	T_ASSERT(!body_parse_mac("02:00:00:00:00", mac));
	T_ASSERT(!body_parse_mac("02:00:00:00:00:a", mac));
	T_ASSERT(!body_parse_mac("02:00:00:00:00:af:", mac));
	T_ASSERT(!body_parse_mac("02:00:00:00:00:af0", mac));
	T_ASSERT(!body_parse_mac("02-00-00-00-00-af", mac));
	T_ASSERT(!body_parse_mac("02:00:00:0g:00:af", mac));
	T_ASSERT(!body_parse_mac("2:00:00:00:00:af", mac));
	T_EQ_BYTES(mac, keep, sizeof(keep));
}

static const struct t_case cases[] = {
	T_CASE(test_starts_dark),
	T_CASE(test_light_cmd),
	T_CASE(test_light_lost_keeps_state),
	T_CASE(test_light_malformed),
	T_CASE(test_vent_cmd),
	T_CASE(test_speed),
	T_CASE(test_gw_status_and_other),
	T_CASE(test_status_timing),
	T_CASE(test_px_render),
	T_CASE(test_px_cap),
	T_CASE(test_needle_map),
	T_CASE(test_needle_profile),
	T_CASE(test_needle_reverse),
	T_CASE(test_vent),
	T_CASE(test_wire_example),
	T_CASE(test_eth_status),
	T_CASE(test_eth_round_trip),
	T_CASE(test_eth_decode_errors),
	T_CASE(test_parse_mac),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
