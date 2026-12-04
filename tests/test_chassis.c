/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Host tests for the chassis node's logic (nodes/chassis/src/chassis.c):
 * the steering potentiometer, the speed knob, the frames, the servo and
 * its hold when WHEEL_CMD stops. Time is simulated, so the tests run in no
 * time.
 */

#include <string.h>

#include "chassis.h"
#include "t.h"

/* Loop step of the simulated sketch. */
#define STEP_MS 10

static struct chassis_conf conf;
static struct chassis node;

/* Default settings, the potentiometer filter off unless a test turns it on. */
static void
setup(uint32_t now, bool filter)
{
	chassis_conf_init(&conf);
	if (!filter)
		conf.pot_shift = 0;
	chassis_init(&node, &conf, now);
}

/*
 * One reading, given three times so that it fills the median window: with
 * the low-pass off, the angle then follows it at once.
 */
static void
pot(uint16_t reading)
{
	chassis_pot(&node, reading);
	chassis_pot(&node, reading);
	chassis_pot(&node, reading);
}

static bool
rx(uint32_t now, uint32_t id, uint8_t len, const uint8_t *data)
{
	struct chassis_frame f;

	memset(&f, 0, sizeof(f));
	f.id = id;
	f.len = len;
	f.fd = len > 8;
	if (len != 0)
		memcpy(f.data, data, len);
	return (chassis_rx(&node, now, &f));
}

/* A WHEEL_CMD for angle ddeg with the given counter. */
static bool
wheel_cmd(uint32_t now, int16_t ddeg, uint8_t counter)
{
	uint8_t d[CHASSIS_WHEEL_CMD_LEN];

	d[0] = (uint8_t)((uint16_t)ddeg >> 8);
	d[1] = (uint8_t)ddeg;
	d[2] = 0;
	d[3] = counter;
	return (rx(now, CHASSIS_ID_WHEEL_CMD, sizeof(d), d));
}

/* Counts the frames with identifier id that chassis_tx() gives at now. */
static unsigned
tx_count(uint32_t now, uint32_t id, struct chassis_frame *last)
{
	struct chassis_frame f;
	unsigned n, guard;

	n = 0;
	for (guard = 0; guard < 16 && chassis_tx(&node, now, &f); guard++) {
		if (f.id == id) {
			n++;
			if (last != NULL)
				*last = f;
		}
	}
	T_ASSERT(guard < 16);
	return (n);
}

/* One loop step of STEP_MS from *now. */
static void
step(uint32_t *now)
{
	*now += STEP_MS;
	chassis_tick(&node, *now);
}

/*
 * Runs loop steps from *now for ms milliseconds (a multiple of STEP_MS)
 * with a WHEEL_CMD for ddeg every 20 ms, as the steering app sends.
 */
static void
drive(uint32_t *now, uint32_t ms, int16_t ddeg)
{
	static uint8_t counter;
	uint32_t end;

	end = *now + ms;
	while (*now != end) {
		if ((*now / STEP_MS) % 2 == 0) {
			counter++;
			if (node.cmd_seen && counter == node.cmd_count)
				counter++;
			(void)wheel_cmd(*now, ddeg, counter);
		}
		step(now);
	}
}

/* Runs loop steps from *now for ms milliseconds (a multiple of STEP_MS). */
static void
run(uint32_t *now, uint32_t ms)
{
	uint32_t end;

	end = *now + ms;
	while (*now != end)
		step(now);
}

static int16_t
be16(const uint8_t *p)
{
	return ((int16_t)(((uint16_t)p[0] << 8) | p[1]));
}

static void
test_due(void)
{
	T_ASSERT(chassis_due(100, 100));
	T_ASSERT(chassis_due(101, 100));
	T_ASSERT(!chassis_due(99, 100));
	/* Across the wrap of the 32-bit counter. */
	T_ASSERT(chassis_due(5, 0xfffffff0u));
	T_ASSERT(!chassis_due(0xfffffff0u, 5));
}

static void
test_pot_mapping(void)
{
	struct chassis_frame f;

	setup(0, false);
	/* The ends of the ADC are the ends of the 270 degree pot. */
	pot(1);
	T_EQ_U32((uint16_t)node.knob_ddeg, (uint16_t)-1349);
	pot(CHASSIS_ADC_MAX - 1);
	T_EQ_U32((uint16_t)node.knob_ddeg, 1349);
	/* The middle is 2047.5 counts; both neighbours round to 0. */
	pot(2047);
	T_EQ_U32((uint16_t)node.knob_ddeg, 0);
	pot(2048);
	T_EQ_U32((uint16_t)node.knob_ddeg, 0);
	/* A quarter of the travel. */
	pot(1024);
	T_EQ_U32((uint16_t)node.knob_ddeg, (uint16_t)-675);
	/* Larger readings count as the maximum, which is not valid. */
	pot(0xffff);
	T_EQ_U32(node.pot_raw, CHASSIS_ADC_MAX);
	T_ASSERT(!node.pot_valid);
	T_EQ_U32((uint16_t)node.knob_ddeg, (uint16_t)-675);
	T_ASSERT(tx_count(0, CHASSIS_ID_HAND_WHEEL, &f) == 1);
}

static void
test_pot_valid(void)
{
	struct chassis_frame f;

	setup(0, false);
	pot(3000);
	T_ASSERT(node.pot_valid);
	T_EQ_U32(chassis_events(&node), CHASSIS_EV_ADC);
	T_ASSERT(tx_count(0, CHASSIS_ID_HAND_WHEEL, &f) == 1);
	T_EQ_U32(f.data[2], CHASSIS_HAND_ADC_VALID);
	T_EQ_U32((uint16_t)be16(&f.data[0]), (uint16_t)node.knob_ddeg);

	/* A wiper wire that came off to ground: invalid, angle kept. */
	pot(0);
	T_ASSERT(!node.pot_valid);
	T_EQ_U32(chassis_events(&node), CHASSIS_EV_NOADC);
	T_ASSERT(tx_count(20, CHASSIS_ID_HAND_WHEEL, &f) == 1);
	T_EQ_U32(f.data[2], 0);
	T_EQ_U32((uint16_t)be16(&f.data[0]), (uint16_t)node.knob_ddeg);
	T_ASSERT(node.knob_ddeg > 0);

	/* Short to the 3V3 rail. */
	pot(CHASSIS_ADC_MAX);
	T_ASSERT(!node.pot_valid);
	/* Back in range. */
	pot(2000);
	T_ASSERT(node.pot_valid);
	T_EQ_U32(chassis_events(&node), CHASSIS_EV_ADC);
}

static void
test_pot_filter(void)
{
	unsigned i;

	setup(0, true);
	pot(1000);
	T_EQ_U32(node.pot_filt, 1000);
	/* A step to 2000 is followed in a few readings, never overshot. */
	for (i = 0; i < 40; i++) {
		chassis_pot(&node, 2000);
		T_ASSERT(node.pot_filt <= 2000);
	}
	T_EQ_U32(node.pot_filt, 2000);
	/* ... and back down the same way. */
	for (i = 0; i < 40; i++)
		chassis_pot(&node, 1000);
	T_EQ_U32(node.pot_filt, 1000);
}

static void
test_pot_spike(void)
{
	setup(0, false);
	pot(2000);
	/* One wild reading among good ones does not reach the angle. */
	chassis_pot(&node, 4000);
	T_EQ_U32(node.pot_filt, 2000);
	chassis_pot(&node, 2000);
	T_EQ_U32(node.pot_filt, 2000);
	chassis_pot(&node, 2000);
	T_EQ_U32(node.pot_filt, 2000);
}

/* Feeds one quadrature step: the contact levels after an edge. */
static void
quad_cycle(struct chassis_quad *q, bool forward)
{
	static const bool fwd[4][2] = { { 0, 1 }, { 1, 1 }, { 1, 0 },
		{ 0, 0 } };
	static const bool bwd[4][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 },
		{ 0, 0 } };
	const bool(*s)[2] = forward ? fwd : bwd;
	unsigned i;

	for (i = 0; i < 4; i++)
		chassis_quad_edge(q, s[i][0], s[i][1]);
}

static void
test_quad(void)
{
	struct chassis_quad q;
	unsigned i;

	chassis_quad_init(&q, 4, true, true);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), 0);
	/* From idle (1, 1) a cycle is 11 -> 10 -> 00 -> 01 -> 11. */
	chassis_quad_init(&q, 4, false, false);
	quad_cycle(&q, true);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), 1);
	quad_cycle(&q, true);
	quad_cycle(&q, true);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), 3);
	quad_cycle(&q, false);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), 2);
	for (i = 0; i < 5; i++)
		quad_cycle(&q, false);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), (uint16_t)-3);

	/* A bounce on one contact goes up and down again: no detent. */
	chassis_quad_init(&q, 4, false, false);
	chassis_quad_edge(&q, false, true);
	chassis_quad_edge(&q, false, false);
	chassis_quad_edge(&q, false, true);
	chassis_quad_edge(&q, false, false);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), 0);
	/* Both contacts at once, or none, is a missed edge: nothing. */
	chassis_quad_edge(&q, true, true);
	chassis_quad_edge(&q, true, true);
	chassis_quad_edge(&q, false, false);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), 0);

	/* Two edges a detent. */
	chassis_quad_init(&q, 2, false, false);
	chassis_quad_edge(&q, false, true);
	chassis_quad_edge(&q, true, true);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), 1);
}

static void
test_quad_wrap(void)
{
	struct chassis_quad q;

	chassis_quad_init(&q, 4, false, false);
	q.count = 32767;
	quad_cycle(&q, true);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), 0x8000);
	quad_cycle(&q, false);
	T_EQ_U32((uint16_t)chassis_quad_count(&q), 0x7fff);
}

static void
test_speed_knob(void)
{
	struct chassis_frame f;
	unsigned i;

	setup(0, false);
	T_EQ_U32(node.speed, 0);
	/* 2 km/h a detent. */
	chassis_encoder(&node, 1);
	T_EQ_U32(node.speed, 20);
	chassis_encoder(&node, 4);
	T_EQ_U32(node.speed, 80);
	/* Down, never below 0. */
	chassis_encoder(&node, -10);
	T_EQ_U32(node.speed, 0);
	T_EQ_U32((uint16_t)node.enc_count, (uint16_t)-10);
	/* Up, never above 120 km/h. */
	chassis_encoder(&node, 100);
	T_EQ_U32(node.speed, CHASSIS_SPEED_MAX_DKMH);
	for (i = 0; i < 5; i++)
		chassis_encoder(&node, (int16_t)(100 + i));
	T_EQ_U32(node.speed, CHASSIS_SPEED_MAX_DKMH);
	/* The speed frame carries both. */
	T_ASSERT(tx_count(0, CHASSIS_ID_SPEED, &f) == 1);
	T_EQ_U32((uint16_t)be16(&f.data[0]), CHASSIS_SPEED_MAX_DKMH);
	T_EQ_U32((uint16_t)be16(&f.data[2]), (uint16_t)node.enc_count);
}

static void
test_speed_encoder_wrap(void)
{
	setup(0, false);
	/* The decoder's count wraps at 16 bits; the speed goes on. */
	node.enc_seen = 32766;
	node.speed = 600;
	chassis_encoder(&node, (int16_t)-32768);
	T_EQ_U32(node.speed, 640);
	chassis_encoder(&node, 32767);
	T_EQ_U32(node.speed, 620);
}

static void
test_push(void)
{
	uint32_t now;

	setup(0, false);
	now = 0;
	chassis_encoder(&node, 10);
	T_EQ_U32(node.speed, 200);
	/* A bounce shorter than the debounce time does nothing. */
	chassis_push(&node, now, true);
	now += 10;
	chassis_push(&node, now, false);
	now += 50;
	chassis_push(&node, now, false);
	T_EQ_U32(node.speed, 200);
	T_EQ_U32(chassis_events(&node) & CHASSIS_EV_PUSH, 0);
	/* A press that holds sets the speed to 0, once. */
	chassis_push(&node, now, true);
	now += 20;
	chassis_push(&node, now, true);
	T_EQ_U32(node.speed, 200);
	now += 20;
	chassis_push(&node, now, true);
	T_EQ_U32(node.speed, 0);
	T_EQ_U32(chassis_events(&node), CHASSIS_EV_PUSH);
	/* Held down, the knob still works, and the push does not repeat. */
	chassis_encoder(&node, 13);
	chassis_push(&node, now + 500, true);
	T_EQ_U32(node.speed, 60);
	T_EQ_U32(chassis_events(&node), 0);
	/* Release, press again. */
	chassis_push(&node, now + 600, false);
	chassis_push(&node, now + 700, false);
	chassis_push(&node, now + 800, true);
	chassis_push(&node, now + 900, true);
	T_EQ_U32(node.speed, 0);
}

static void
test_hand_wheel_frame(void)
{
	struct chassis_frame f;
	uint32_t now;
	unsigned sent;

	setup(0, false);
	pot(3000);
	/* The frame from the catalogue: ID 0x320, 4 bytes, classic CAN. */
	T_ASSERT(chassis_tx(&node, 0, &f));
	T_EQ_U32(f.id, 0x320);
	T_EQ_U32(f.len, 4);
	T_ASSERT(!f.fd);
	T_ASSERT(!f.brs);
	T_ASSERT(!f.ext);
	T_EQ_U32((uint16_t)be16(&f.data[0]), (uint16_t)node.knob_ddeg);
	T_EQ_U32(f.data[2], 1);
	T_EQ_U32(f.data[3], 0);
	T_ASSERT(node.knob_ddeg == 628);
	/* 50 Hz: one every 20 ms, with a counter that goes up by one. */
	sent = 0;
	for (now = 1; now <= 1000; now++) {
		if (tx_count(now, CHASSIS_ID_HAND_WHEEL, &f) == 1) {
			sent++;
			T_EQ_U32(f.data[3], (uint8_t)sent);
		}
	}
	T_EQ_U32(sent, 50);
}

static void
test_speed_frame(void)
{
	struct chassis_frame f;
	uint32_t now;
	unsigned sent;

	setup(0, false);
	chassis_encoder(&node, 20);
	chassis_encoder(&node, 17);
	/* Move the servo to 15.0 degrees. */
	now = 0;
	drive(&now, 500, 150);
	T_EQ_U32((uint16_t)node.applied, 150);
	T_ASSERT(tx_count(now, CHASSIS_ID_SPEED, &f) == 1);
	T_EQ_U32(f.id, 0x330);
	T_EQ_U32(f.len, 16);
	T_ASSERT(f.fd);
	T_ASSERT(f.brs);
	T_ASSERT(!f.ext);
	T_EQ_U32((uint16_t)be16(&f.data[0]), 340);
	T_EQ_U32((uint16_t)be16(&f.data[2]), 17);
	T_EQ_U32(f.data[4], 0);
	T_EQ_U32(f.data[5] | f.data[6] | f.data[7], 0);
	T_EQ_U32((uint16_t)be16(&f.data[8]), 150);
	T_EQ_U32(f.data[10] | f.data[11] | f.data[12] | f.data[13] |
		f.data[14] | f.data[15],
	    0);
	/* 20 Hz, counter up by one. */
	sent = 0;
	for (; now <= 1500; now++) {
		if (tx_count(now + 1, CHASSIS_ID_SPEED, &f) == 1) {
			sent++;
			T_EQ_U32(f.data[4], (uint8_t)sent);
		}
	}
	T_EQ_U32(sent, 20);
}

static void
test_applied_negative(void)
{
	struct chassis_frame f;
	uint32_t now;

	setup(0, false);
	now = 0;
	drive(&now, 500, -300);
	T_ASSERT(tx_count(now, CHASSIS_ID_SPEED, &f) == 1);
	T_EQ_U32(f.data[8], 0xfe);
	T_EQ_U32(f.data[9], 0xd4);
}

static void
test_counter_wrap(void)
{
	struct chassis_frame f;
	uint32_t now;
	unsigned i;

	setup(0, false);
	for (i = 0, now = 0; i < 260; i++, now += 20) {
		T_ASSERT(tx_count(now, CHASSIS_ID_HAND_WHEEL, &f) == 1);
		T_EQ_U32(f.data[3], (uint8_t)i);
	}
	setup(0, false);
	for (i = 0, now = 0; i < 260; i++, now += 50) {
		chassis_tick(&node, now);
		T_ASSERT(tx_count(now, CHASSIS_ID_SPEED, &f) == 1);
		T_EQ_U32(f.data[4], (uint8_t)i);
	}
}

static void
test_tx_after_stall(void)
{
	uint32_t now;

	setup(0, false);
	T_ASSERT(tx_count(0, CHASSIS_ID_HAND_WHEEL, NULL) == 1);
	/* The loop stalls for a second: one frame, not a burst. */
	now = 1000;
	T_ASSERT(tx_count(now, CHASSIS_ID_HAND_WHEEL, NULL) == 1);
	T_ASSERT(tx_count(now, CHASSIS_ID_HAND_WHEEL, NULL) == 0);
	T_ASSERT(tx_count(now + 19, CHASSIS_ID_HAND_WHEEL, NULL) == 0);
	T_ASSERT(tx_count(now + 20, CHASSIS_ID_HAND_WHEEL, NULL) == 1);
}

static void
test_zero_periods(void)
{
	setup(0, false);
	conf.hand_ms = 0;
	conf.speed_ms = 0;
	/* A zero period is one millisecond, not an endless loop. */
	T_ASSERT(tx_count(1, CHASSIS_ID_HAND_WHEEL, NULL) == 1);
	T_ASSERT(tx_count(1, CHASSIS_ID_SPEED, NULL) == 0);
	T_ASSERT(tx_count(2, CHASSIS_ID_HAND_WHEEL, NULL) == 1);
}

static void
test_rx_checks(void)
{
	static const uint8_t d4[4] = { 0x00, 0x64, 0x00, 0x01 };
	static const uint8_t d3[3] = { 0x00, 0x64, 0x00 };
	static const uint8_t gw[2] = { 0x03, 0x05 };
	struct chassis_frame f;

	setup(0, false);
	/* Too short: dropped and counted. */
	T_ASSERT(!rx(0, CHASSIS_ID_WHEEL_CMD, sizeof(d3), d3));
	T_EQ_U32(node.stats.rx_short, 1);
	T_ASSERT(!node.cmd_seen);
	T_ASSERT(!rx(0, CHASSIS_ID_GW_STATUS, 1, gw));
	T_EQ_U32(node.stats.rx_short, 2);
	/* Another identifier. */
	T_ASSERT(!rx(0, 0x130, sizeof(d4), d4));
	T_EQ_U32(node.stats.rx_other, 1);
	/* A 29-bit identifier with our number is not ours. */
	memset(&f, 0, sizeof(f));
	f.id = CHASSIS_ID_WHEEL_CMD;
	f.ext = true;
	f.len = 4;
	T_ASSERT(!chassis_rx(&node, 0, &f));
	T_EQ_U32(node.stats.rx_other, 2);
	T_ASSERT(!node.cmd_seen);
	/* The real thing. */
	T_ASSERT(rx(0, CHASSIS_ID_WHEEL_CMD, sizeof(d4), d4));
	T_EQ_U32(node.stats.rx_cmd, 1);
	T_ASSERT(node.cmd_seen);
	T_EQ_U32((uint16_t)node.target, 100);
	/* A longer frame, from an FD sender, reads the same. */
	{
		uint8_t d8[8] = { 0x00, 0x32, 0x00, 0x02, 0xaa, 0xaa, 0xaa,
			0xaa };

		T_ASSERT(rx(0, CHASSIS_ID_WHEEL_CMD, sizeof(d8), d8));
		T_EQ_U32((uint16_t)node.target, 50);
	}
}

static void
test_rx_clamp(void)
{
	setup(0, false);
	/* Beyond the catalogue's range: held at the end. */
	T_ASSERT(wheel_cmd(0, 301, 1));
	T_EQ_U32((uint16_t)node.target, 300);
	T_ASSERT(wheel_cmd(0, 32767, 2));
	T_EQ_U32((uint16_t)node.target, 300);
	T_ASSERT(wheel_cmd(0, -301, 3));
	T_EQ_U32((uint16_t)node.target, (uint16_t)-300);
	T_ASSERT(wheel_cmd(0, -32768, 4));
	T_EQ_U32((uint16_t)node.target, (uint16_t)-300);
}

static void
test_gw_status(void)
{
	static const uint8_t up[2] = { 0x03, 0x00 };
	static const uint8_t can_down[2] = { 0x02, 0x01 };

	setup(0, false);
	T_ASSERT(rx(0, CHASSIS_ID_GW_STATUS, 2, up));
	T_EQ_U32(chassis_events(&node), CHASSIS_EV_GATEWAY);
	T_ASSERT(rx(100, CHASSIS_ID_GW_STATUS, 2, up));
	T_EQ_U32(chassis_events(&node), 0);
	T_ASSERT(rx(200, CHASSIS_ID_GW_STATUS, 2, can_down));
	T_EQ_U32(chassis_events(&node), CHASSIS_EV_GATEWAY);
	T_EQ_U32(node.gw_bits, 2);
	T_EQ_U32(node.stats.rx_gw, 3);
	/* The gateway's status does not move the servo or end the hold. */
	T_ASSERT(node.stale);
	T_EQ_U32((uint16_t)node.target, 0);
}

static void
test_hold_at_start(void)
{
	uint32_t now;

	setup(0, false);
	now = 0;
	/* No WHEEL_CMD yet: the servo holds the centre. */
	T_ASSERT(node.stale);
	run(&now, 1000);
	T_EQ_U32((uint16_t)node.applied, 0);
	T_EQ_U32(chassis_servo_us(&node), 1500);
	T_EQ_U32(chassis_events(&node), 0);
}

static void
test_hold_on_loss(void)
{
	uint32_t now;
	uint8_t n;
	int16_t held;

	setup(0, false);
	now = 0;
	n = 0;
	/* WHEEL_CMD every 20 ms, rising by 2 degrees a step. */
	for (; now < 400; now += 20) {
		T_ASSERT(wheel_cmd(now, (int16_t)(now / 2), n++));
		chassis_tick(&node, now);
	}
	T_EQ_U32(chassis_events(&node), CHASSIS_EV_FRESH);
	T_ASSERT(!node.stale);
	held = node.applied;
	T_ASSERT(held > 0);
	/* The last frame was at 380. Nothing for 299 ms: still live. */
	chassis_tick(&node, 379 + 300);
	T_ASSERT(!node.stale);
	/* At 300 ms: the servo stops where it is. */
	chassis_tick(&node, 380 + 300);
	T_ASSERT(node.stale);
	T_EQ_U32(chassis_events(&node), CHASSIS_EV_STALE);
	held = node.applied;
	now = 380 + 300;
	/* It does not move on, however long nothing comes. */
	run(&now, 5000);
	T_EQ_U32((uint16_t)node.applied, (uint16_t)held);
	T_EQ_U32((uint16_t)node.target, (uint16_t)held);
	/* A frame brings it back. */
	T_ASSERT(wheel_cmd(now, -100, n++));
	T_ASSERT(!node.stale);
	T_EQ_U32(chassis_events(&node), CHASSIS_EV_FRESH);
	drive(&now, 1000, -100);
	T_EQ_U32((uint16_t)node.applied, (uint16_t)-100);
}

static void
test_hold_repeated_counter(void)
{
	uint32_t now;

	setup(0, false);
	now = 0;
	T_ASSERT(wheel_cmd(now, 100, 9));
	chassis_tick(&node, now);
	/*
	 * The same frame again and again does not keep the servo live: the
	 * counter has not moved, so the sender is not there.
	 */
	for (; now < 1000; now += 20) {
		T_ASSERT(wheel_cmd(now, 100, 9));
		chassis_tick(&node, now);
	}
	T_ASSERT(node.stale);
	T_ASSERT(node.stats.rx_repeat > 10);
	T_EQ_U32(node.stats.rx_cmd, 1);
	/* The next counter value is a new frame. */
	T_ASSERT(wheel_cmd(now, 100, 10));
	T_ASSERT(!node.stale);
	/* A counter that wraps from 255 to 0 is a new frame as well. */
	T_ASSERT(wheel_cmd(now + 20, 100, 255));
	T_ASSERT(wheel_cmd(now + 40, 100, 0));
	T_EQ_U32(node.stats.rx_cmd, 4);
}

static void
test_slew(void)
{
	uint32_t now;
	int16_t last;

	setup(0, false);
	now = 0;
	T_ASSERT(wheel_cmd(now, 300, 1));
	last = 0;
	/* 90 degrees a second: 0.9 degrees, 9 units, every 10 ms. */
	while (node.applied != 300) {
		T_ASSERT(now < 1000);
		step(&now);
		/* Keep the command live. */
		if (now % 100 == 0)
			(void)wheel_cmd(now, 300, (uint8_t)(now / 100 + 1));
		T_ASSERT(node.applied >= last);
		T_ASSERT(node.applied - last <= 9);
		last = node.applied;
	}
	/* 30 degrees at 90 degrees a second: a third of a second. */
	T_EQ_U32(now, 340);
	/* The whole way back, too. */
	(void)wheel_cmd(now, -300, 200);
	while (node.applied != -300) {
		T_ASSERT(now < 2000);
		step(&now);
		if (now % 100 == 0)
			(void)wheel_cmd(now, -300, (uint8_t)(now / 100));
	}
	T_ASSERT(now - 340 >= 660 && now - 340 <= 680);
}

static void
test_slew_after_stall(void)
{
	setup(0, false);
	T_ASSERT(wheel_cmd(0, 300, 1));
	chassis_tick(&node, 0);
	/*
	 * The loop stalls for a second, and the next frame is waiting: the
	 * servo moves no further than 100 ms' worth.
	 */
	T_ASSERT(wheel_cmd(1000, 300, 2));
	chassis_tick(&node, 1000);
	T_ASSERT(node.applied <= 90);
	T_ASSERT(node.applied > 0);
}

static void
test_servo_us(void)
{
	uint32_t now;

	setup(0, false);
	now = 0;
	T_EQ_U32(chassis_servo_us(&node), 1500);
	drive(&now, 400, 300);
	T_EQ_U32(chassis_servo_us(&node), 1800);
	drive(&now, 700, -300);
	T_EQ_U32(chassis_servo_us(&node), 1200);
	drive(&now, 700, 5);
	/* 0.5 degrees: 5 microseconds. */
	T_EQ_U32(chassis_servo_us(&node), 1505);
	/* The servo the other way round. */
	conf.servo_invert = true;
	T_EQ_U32(chassis_servo_us(&node), 1495);
}

static void
test_selftest(void)
{
	uint32_t now;
	int16_t lo, hi;
	uint16_t us;

	setup(0, false);
	now = 0;
	T_ASSERT(wheel_cmd(now, 100, 1));
	chassis_tick(&node, now);
	chassis_selftest(&node, now, true);
	/* WHEEL_CMD is read and ignored while the sweep owns the servo. */
	T_ASSERT(wheel_cmd(now, 250, 2));
	T_EQ_U32(node.stats.rx_cmd, 1);
	lo = hi = 0;
	for (; now < 12000; now += STEP_MS) {
		chassis_tick(&node, now);
		if (node.applied < lo)
			lo = node.applied;
		if (node.applied > hi)
			hi = node.applied;
		us = chassis_servo_us(&node);
		T_ASSERT(us >= 1200 && us <= 1800);
	}
	/* The sweep reaches both ends and stays inside the range. */
	T_EQ_U32((uint16_t)hi, 300);
	T_EQ_U32((uint16_t)lo, (uint16_t)-300);
	/* Off: the servo holds where it is, until a WHEEL_CMD. */
	chassis_selftest(&node, now, false);
	T_ASSERT(node.stale);
	run(&now, 1000);
	T_EQ_U32((uint16_t)node.applied, (uint16_t)node.target);
	{
		int16_t at = node.applied;

		run(&now, 1000);
		T_EQ_U32((uint16_t)node.applied, (uint16_t)at);
	}
	/* The counter the sweep ignored is a new frame afterwards. */
	drive(&now, 1000, 0);
	T_ASSERT(!node.stale);
	T_EQ_U32((uint16_t)node.applied, 0);
}

static void
test_status_led(void)
{
	setup(0, false);
	/* Controller down: fast blink. */
	T_ASSERT(!chassis_status_led(&node, 0, false));
	T_ASSERT(chassis_status_led(&node, 100, false));
	T_ASSERT(!chassis_status_led(&node, 200, false));
	/* Holding: slow blink. */
	T_ASSERT(!chassis_status_led(&node, 100, true));
	T_ASSERT(chassis_status_led(&node, 500, true));
	T_ASSERT(!chassis_status_led(&node, 1000, true));
	/* WHEEL_CMD arriving: steady. */
	T_ASSERT(wheel_cmd(500, 0, 1));
	T_ASSERT(chassis_status_led(&node, 1000, true));
	T_ASSERT(chassis_status_led(&node, 600, true));
}

static const struct t_case cases[] = {
	T_CASE(test_due),
	T_CASE(test_pot_mapping),
	T_CASE(test_pot_valid),
	T_CASE(test_pot_filter),
	T_CASE(test_pot_spike),
	T_CASE(test_quad),
	T_CASE(test_quad_wrap),
	T_CASE(test_speed_knob),
	T_CASE(test_speed_encoder_wrap),
	T_CASE(test_push),
	T_CASE(test_hand_wheel_frame),
	T_CASE(test_speed_frame),
	T_CASE(test_applied_negative),
	T_CASE(test_counter_wrap),
	T_CASE(test_tx_after_stall),
	T_CASE(test_zero_periods),
	T_CASE(test_rx_checks),
	T_CASE(test_rx_clamp),
	T_CASE(test_gw_status),
	T_CASE(test_hold_at_start),
	T_CASE(test_hold_on_loss),
	T_CASE(test_hold_repeated_counter),
	T_CASE(test_slew),
	T_CASE(test_slew_after_stall),
	T_CASE(test_servo_us),
	T_CASE(test_selftest),
	T_CASE(test_status_led),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
