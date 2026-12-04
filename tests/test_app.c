/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the app channel's messages in gw_app.c: the message layout,
 * the checks of each request, when a waiting request has news, how the
 * frames of the ring are packed into a reply, and the table of held
 * requests. The frames are those of the layers catalogue
 * (config/layers.conf.example): HAND_WHEEL 0x320 and CHASSIS_SPEED 0x330
 * on CAN, BODY_STATUS 0x130 on 10BASE-T1S, and WHEEL_CMD 0x240 and
 * LIGHT_CMD 0x230 sent by apps.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "gw_app.h"
#include "gw_app_msg.h"
#include "gw_frame.h"
#include "ring.h"
#include "t.h"

/* The bus bits: both buses up. */
#define UP_BOTH 0x03

static struct ring r;

static struct gw_frame
frame(uint32_t id, uint8_t flags, uint8_t len, const uint8_t *data)
{
	struct gw_frame f;

	memset(&f, 0, sizeof(f));
	f.id = id;
	f.flags = flags;
	f.len = len;
	if (len != 0)
		memcpy(f.data, data, len);
	return (f);
}

static uint32_t
push(enum gw_bus bus, uint32_t id, uint8_t b0)
{
	struct gw_frame f = frame(id, 0, 1, &b0);

	return (ring_push(&r, bus, &f));
}

/* A request for one (bus, identifier) pair. */
static zw_gw_wait_t
wait1(uint8_t bus, uint32_t id, uint32_t after_seq, uint8_t bus_up)
{
	zw_gw_wait_t w;

	memset(&w, 0, sizeof(w));
	w.hdr.type = ZW_GW_WAIT;
	w.after_seq = after_seq;
	w.bus_up = bus_up;
	w.count = 1;
	w.sub[0].bus = bus;
	w.sub[0].id = id;
	return (w);
}

static void
test_layout(void)
{
	T_EQ_U32(ZW_GW_WAIT, 0x200);
	T_EQ_U32(ZW_GW_SEND, 0x201);
	T_EQ_U32(ZW_BUS_CAN, 0);
	T_EQ_U32(ZW_BUS_T1S, 1);
	T_EQ_U32(offsetof(zw_frame_t, data), 8);
	T_EQ_U32(offsetof(zw_gw_wait_t, after_seq), 4);
	T_EQ_U32(offsetof(zw_gw_wait_t, sub), 12);
	T_EQ_U32(offsetof(zw_gw_wait_reply_t, dropped), 6);
	T_EQ_U32(offsetof(zw_gw_wait_reply_t, f), 8);
	T_EQ_U32(offsetof(zw_gw_send_t, f), 4);
}

static void
test_wait_check(void)
{
	zw_gw_wait_t w = wait1(ZW_BUS_CAN, 0x320, 0, 0);
	size_t one = offsetof(zw_gw_wait_t, sub) + sizeof(zw_sub_t);

	T_EQ_U32(gw_app_wait_check(&w, sizeof(w)), 0);
	/* Only the pairs in use need to arrive. */
	T_EQ_U32(gw_app_wait_check(&w, one), 0);
	T_EQ_U32(gw_app_wait_check(&w, one - 1), EINVAL);
	T_EQ_U32(gw_app_wait_check(&w, 4), EINVAL);
	w.count = 0;
	T_EQ_U32(gw_app_wait_check(&w, sizeof(w)), EINVAL);
	w.count = 17;
	T_EQ_U32(gw_app_wait_check(&w, sizeof(w)), EINVAL);
	w.count = 16;
	T_EQ_U32(gw_app_wait_check(&w, sizeof(w)), 0);
	w = wait1(2, 0x320, 0, 0);
	T_EQ_U32(gw_app_wait_check(&w, sizeof(w)), EINVAL);
	w = wait1(ZW_BUS_T1S, 0x800, 0, 0);
	T_EQ_U32(gw_app_wait_check(&w, sizeof(w)), EINVAL);
	w = wait1(ZW_BUS_T1S, 0x7ff, 0, 0);
	T_EQ_U32(gw_app_wait_check(&w, sizeof(w)), 0);
}

/* 0 means "from now on": frames already in the ring are not news. */
static void
test_from_now_on(void)
{
	zw_gw_wait_reply_t rep;
	zw_gw_wait_t w;
	uint32_t after;

	ring_init(&r);
	push(GW_BUS_CAN, 0x320, 1);
	push(GW_BUS_CAN, 0x320, 2);
	w = wait1(ZW_BUS_CAN, 0x320, 0, UP_BOTH);
	after = gw_app_wait_after(&r, &w);
	T_EQ_U32(after, 2);
	T_ASSERT(!gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	push(GW_BUS_CAN, 0x320, 3);
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	T_EQ_U32(rep.count, 1);
	T_EQ_U32(rep.f[0].data[0], 3);
	T_EQ_U32(rep.last_seq, 3);

	w.after_seq = 1;
	T_EQ_U32(gw_app_wait_after(&r, &w), 1);
}

/* A change of the bus bits is news, with no frames. */
static void
test_bus_up_news(void)
{
	zw_gw_wait_reply_t rep;
	zw_gw_wait_t w;
	uint32_t after;

	ring_init(&r);
	w = wait1(ZW_BUS_T1S, 0x130, 0, 0);
	after = gw_app_wait_after(&r, &w);
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	T_EQ_U32(rep.count, 0);
	T_EQ_U32(rep.bus_up, UP_BOTH);
	T_EQ_U32(rep.last_seq, 0);
	w.bus_up = UP_BOTH;
	T_ASSERT(!gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	/* The 10BASE-T1S bus goes down. */
	T_ASSERT(gw_app_wait_reply(&r, 0x01, &w, &after, &rep));
	T_EQ_U32(rep.bus_up, 0x01);
}

/*
 * Steering: HAND_WHEEL from CAN reaches the app that waits for it, and
 * only that frame, with its bytes, as a classic frame.
 */
static void
test_steering_frame(void)
{
	static const uint8_t hw[4] = { 0xfc, 0x18, 0x01, 0x07 };
	static const uint8_t bs[8] = { 0, 0, 255, 80, 0, 0, 40, 9 };
	zw_gw_wait_reply_t rep;
	struct gw_frame f;
	zw_gw_wait_t w;
	uint32_t after;

	ring_init(&r);
	w = wait1(ZW_BUS_CAN, 0x320, 0, UP_BOTH);
	after = gw_app_wait_after(&r, &w);
	f = frame(0x130, 0, 8, bs);
	ring_push(&r, GW_BUS_T1S, &f);
	/* The same identifier on the other bus is not wanted. */
	f = frame(0x320, 0, 4, hw);
	ring_push(&r, GW_BUS_T1S, &f);
	/* Nor a 29-bit identifier of the same value. */
	f = frame(0x320, GW_F_EFF, 4, hw);
	ring_push(&r, GW_BUS_CAN, &f);
	T_ASSERT(!gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	T_EQ_U32(after, 3);

	f = frame(0x320, 0, 4, hw);
	ring_push(&r, GW_BUS_CAN, &f);
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	T_EQ_U32(rep.count, 1);
	T_EQ_U32(rep.last_seq, 4);
	T_EQ_U32(rep.dropped, 0);
	T_EQ_U32(rep.f[0].id, 0x320);
	T_EQ_U32(rep.f[0].bus, ZW_BUS_CAN);
	T_EQ_U32(rep.f[0].len, 4);
	T_EQ_U32(rep.f[0].fd, 0);
	T_EQ_BYTES(rep.f[0].data, hw, 4);
	T_EQ_U32(rep.f[0].data[4], 0);
}

/* CHASSIS_SPEED is packed as a 16-byte CAN FD frame. */
static void
test_speed_frame(void)
{
	static const uint8_t speed[16] = { 0x01, 0x90, 0x00, 0xc8, 0x2a, 0, 0,
		0, 0xff, 0x9c, 0, 0, 0, 0, 0, 0 };
	zw_gw_wait_reply_t rep;
	struct gw_frame f;
	zw_gw_wait_t w;
	uint32_t after;

	ring_init(&r);
	w = wait1(ZW_BUS_CAN, 0x330, 0, UP_BOTH);
	w.count = 2;
	w.sub[1].bus = ZW_BUS_T1S;
	w.sub[1].id = 0x130;
	after = gw_app_wait_after(&r, &w);
	f = frame(0x330, GW_F_FD | GW_F_BRS, 16, speed);
	ring_push(&r, GW_BUS_CAN, &f);
	push(GW_BUS_T1S, 0x130, 9);
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	T_EQ_U32(rep.count, 2);
	T_EQ_U32(rep.f[0].id, 0x330);
	T_EQ_U32(rep.f[0].fd, 1);
	T_EQ_U32(rep.f[0].len, 16);
	T_EQ_BYTES(rep.f[0].data, speed, 16);
	T_EQ_U32(rep.f[1].id, 0x130);
	T_EQ_U32(rep.f[1].bus, ZW_BUS_T1S);
}

/* More frames than one reply carries: the rest come with the next. */
static void
test_full_reply(void)
{
	zw_gw_wait_reply_t rep;
	zw_gw_wait_t w;
	uint32_t after, i;

	ring_init(&r);
	w = wait1(ZW_BUS_CAN, 0x320, 0, UP_BOTH);
	after = gw_app_wait_after(&r, &w);
	for (i = 1; i <= 10; i++) {
		push(GW_BUS_CAN, 0x320, (uint8_t)i);
		push(GW_BUS_CAN, 0x330, (uint8_t)i);
	}
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	T_EQ_U32(rep.count, 8);
	T_EQ_U32(rep.f[7].data[0], 8);
	/* 0x320 number 9 is frame 17. */
	T_EQ_U32(rep.last_seq, 16);

	w.after_seq = rep.last_seq;
	after = gw_app_wait_after(&r, &w);
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	T_EQ_U32(rep.count, 2);
	T_EQ_U32(rep.f[0].data[0], 9);
	T_EQ_U32(rep.f[1].data[0], 10);
	T_EQ_U32(rep.last_seq, 20);
}

/* Frames a slow reader wanted but lost from the ring are counted. */
static void
test_dropped(void)
{
	zw_gw_wait_reply_t rep;
	zw_gw_wait_t w;
	uint32_t after, i;

	ring_init(&r);
	push(GW_BUS_CAN, 0x320, 0);
	w = wait1(ZW_BUS_CAN, 0x320, 1, UP_BOTH);
	/* Frames 2 to 101: 0x320 on even numbers, 0x330 on odd ones. */
	for (i = 2; i <= 101; i++)
		push(GW_BUS_CAN, i % 2 == 0 ? 0x320 : 0x330, (uint8_t)i);
	after = gw_app_wait_after(&r, &w);
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	/* The ring holds 38 to 101; 2 to 37 hold 18 even numbers. */
	T_EQ_U32(rep.dropped, 18);
	T_EQ_U32(rep.count, 8);
	T_EQ_U32(rep.f[0].data[0], 38);
}

/* Lost frames whose identifiers are gone too are all counted. */
static void
test_dropped_unknown(void)
{
	zw_gw_wait_reply_t rep;
	zw_gw_wait_t w;
	uint32_t after, i;

	ring_init(&r);
	push(GW_BUS_CAN, 0x320, 0);
	w = wait1(ZW_BUS_CAN, 0x320, 1, UP_BOTH);
	for (i = 2; i <= 2001; i++)
		push(GW_BUS_T1S, 0x130, 0);
	after = gw_app_wait_after(&r, &w);
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	/* Identifiers are kept for 978 to 2001: 2 to 977 are unknown. */
	T_EQ_U32(rep.dropped, 976);
	T_EQ_U32(rep.count, 0);
	T_EQ_U32(rep.last_seq, 2001);
}

/*
 * A held request moves on with each check, so a long run of frames it
 * does not want never counts as lost.
 */
static void
test_held_moves_on(void)
{
	zw_gw_wait_reply_t rep;
	zw_gw_wait_t w;
	uint32_t after, i, j;

	ring_init(&r);
	w = wait1(ZW_BUS_T1S, 0x130, 0, UP_BOTH);
	after = gw_app_wait_after(&r, &w);
	for (i = 0; i < 100; i++) {
		for (j = 0; j < 30; j++)
			push(GW_BUS_CAN, 0x320, 0);
		T_ASSERT(!gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	}
	push(GW_BUS_T1S, 0x130, 5);
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	T_EQ_U32(rep.dropped, 0);
	T_EQ_U32(rep.count, 1);
}

/* A sequence number newer than the ring's: the gateway started again. */
static void
test_restarted(void)
{
	zw_gw_wait_reply_t rep;
	zw_gw_wait_t w;
	uint32_t after;

	ring_init(&r);
	push(GW_BUS_CAN, 0x320, 0);
	push(GW_BUS_CAN, 0x320, 0);
	w = wait1(ZW_BUS_CAN, 0x320, 5000, UP_BOTH);
	after = gw_app_wait_after(&r, &w);
	T_ASSERT(gw_app_wait_reply(&r, UP_BOTH, &w, &after, &rep));
	T_EQ_U32(rep.count, 0);
	T_EQ_U32(rep.dropped, 0);
	T_EQ_U32(rep.last_seq, 2);
}

static zw_gw_send_t
send1(uint8_t bus, uint32_t id, uint8_t fd, uint8_t len)
{
	zw_gw_send_t s;
	unsigned i;

	memset(&s, 0, sizeof(s));
	s.hdr.type = ZW_GW_SEND;
	s.f.bus = bus;
	s.f.id = id;
	s.f.fd = fd;
	s.f.len = len;
	for (i = 0; i < len && i < sizeof(s.f.data); i++)
		s.f.data[i] = (uint8_t)(0xa0 + i);
	return (s);
}

/* WHEEL_CMD and LIGHT_CMD as the apps send them. */
static void
test_send_frames(void)
{
	static const uint8_t wheel[4] = { 0xa0, 0xa1, 0xa2, 0xa3 };
	struct gw_frame f;
	enum gw_bus bus;
	zw_gw_send_t s;

	s = send1(ZW_BUS_CAN, 0x240, 0, 4);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), 0);
	T_EQ_U32(bus, GW_BUS_CAN);
	T_EQ_U32(f.id, 0x240);
	T_EQ_U32(f.len, 4);
	T_EQ_U32(f.flags, 0);
	T_EQ_BYTES(f.data, wheel, 4);

	s = send1(ZW_BUS_T1S, 0x230, 0, 6);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), 0);
	T_EQ_U32(bus, GW_BUS_T1S);
	T_EQ_U32(f.len, 6);
	T_EQ_U32(f.flags, 0);

	/* Only the bytes in use need to arrive. */
	T_EQ_U32(gw_app_send_check(&s, offsetof(zw_gw_send_t, f.data) + 6, &bus,
		     &f),
	    0);
	T_EQ_U32(gw_app_send_check(&s, offsetof(zw_gw_send_t, f.data) + 5, &bus,
		     &f),
	    EINVAL);
}

/* fd 1: CAN FD, with bit rate switching on CAN only. */
static void
test_send_fd(void)
{
	struct gw_frame f;
	enum gw_bus bus;
	zw_gw_send_t s;

	s = send1(ZW_BUS_CAN, 0x330, 1, 16);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), 0);
	T_EQ_U32(f.flags, GW_F_FD | GW_F_BRS);
	T_EQ_U32(f.len, 16);
	s = send1(ZW_BUS_T1S, 0x330, 1, 16);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), 0);
	T_EQ_U32(f.flags, GW_F_FD);
	s = send1(ZW_BUS_CAN, 0x330, 1, 64);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), 0);
}

static void
test_send_bad(void)
{
	struct gw_frame f;
	enum gw_bus bus;
	zw_gw_send_t s;

	s = send1(2, 0x230, 0, 6);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), EINVAL);
	s = send1(ZW_BUS_T1S, 0x800, 0, 6);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), EINVAL);
	s = send1(ZW_BUS_CAN, 0x240, 0, 9);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), EINVAL);
	s = send1(ZW_BUS_CAN, 0x240, 1, 9);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), EINVAL);
	s = send1(ZW_BUS_CAN, 0x240, 2, 4);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), EINVAL);
	s = send1(ZW_BUS_CAN, 0x240, 1, 65);
	T_EQ_U32(gw_app_send_check(&s, sizeof(s), &bus, &f), EINVAL);
	s = send1(ZW_BUS_CAN, 0x240, 0, 4);
	T_EQ_U32(gw_app_send_check(&s, 4, &bus, &f), EINVAL);
}

static void
test_waiters(void)
{
	static struct gw_app_waiters ws;
	struct gw_app_waiter *a, *b;
	zw_gw_wait_t w = wait1(ZW_BUS_CAN, 0x320, 0, 0);
	unsigned i;

	memset(&ws, 0, sizeof(ws));
	a = gw_app_park(&ws, 11, 5, &w, 7);
	b = gw_app_park(&ws, 12, 6, &w, 7);
	gw_app_park(&ws, 13, 5, &w, 7);
	T_ASSERT(a != NULL && b != NULL);
	T_EQ_U32(ws.n, 3);
	T_ASSERT(gw_app_find(&ws, 12) == b);
	T_ASSERT(gw_app_find(&ws, 99) == NULL);
	T_ASSERT(gw_app_find(&ws, 0) == NULL);
	if (a != NULL)
		T_EQ_U32(a->after, 7);

	/* A client that goes drops all of its requests. */
	T_EQ_U32(gw_app_drop_client(&ws, 5), 2);
	T_EQ_U32(ws.n, 1);
	T_ASSERT(gw_app_find(&ws, 11) == NULL);
	if (b != NULL)
		gw_app_unpark(&ws, b);
	T_EQ_U32(ws.n, 0);

	for (i = 0; i < GW_APP_WAITERS; i++)
		T_ASSERT(gw_app_park(&ws, 100 + i, 1, &w, 0) != NULL);
	T_ASSERT(gw_app_park(&ws, 200, 1, &w, 0) == NULL);
	T_EQ_U32(ws.n, GW_APP_WAITERS);
}

static const struct t_case cases[] = {
	T_CASE(test_layout),
	T_CASE(test_wait_check),
	T_CASE(test_from_now_on),
	T_CASE(test_bus_up_news),
	T_CASE(test_steering_frame),
	T_CASE(test_speed_frame),
	T_CASE(test_full_reply),
	T_CASE(test_dropped),
	T_CASE(test_dropped_unknown),
	T_CASE(test_held_moves_on),
	T_CASE(test_restarted),
	T_CASE(test_send_frames),
	T_CASE(test_send_fd),
	T_CASE(test_send_bad),
	T_CASE(test_waiters),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
