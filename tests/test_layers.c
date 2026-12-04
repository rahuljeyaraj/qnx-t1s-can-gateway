/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The layered car bench, played on the fake two-bus bench (bench.h) with
 * config/layers.conf.example: its one route, speed, and the frames that
 * only local processes take through the app channel, which no route may
 * forward.
 *
 * CHASSIS_SPEED 0x330 is 16 bytes of CAN FD with bit rate switching:
 * speed in 0.1 km/h and the encoder count (big-endian), a counter, then
 * the applied wheel angle in bytes 8 and 9. The file sends GW_STATUS
 * every 100 ms.
 */

#include <stdbool.h>

#include "bench.h"
#include "t.h"

#ifndef LAYERS_CONF
#error "LAYERS_CONF names config/layers.conf.example; see tests/Makefile"
#endif

/*
 * 40.0 km/h, encoder count 20, counter 7, and 41.0 km/h, count 21,
 * counter 8; the wheel angle -10.0 degrees in both.
 */
#define SPEED_40 "0x330 01 90 00 14 07 00 00 00 ff 9c 00 00 00 00 00 00"
#define SPEED_41 "0x330 01 9a 00 15 08 00 00 00 ff 9c 00 00 00 00 00 00"

/* The speed goes to the body node unchanged, every frame at once. */
static void
test_speed_to_needle(void)
{
	T_ASSERT(bench_run_file("speed", LAYERS_CONF,
	    "at 10 can fd brs " SPEED_40 "\n"
	    "expect t1s fd brs " SPEED_40 "\n"
	    "at 60 can fd brs " SPEED_41 "\n"
	    "expect t1s fd brs " SPEED_41 "\n"
	    "at 61 can fd brs " SPEED_40 "\n"
	    "expect t1s fd brs " SPEED_40 "\n"
	    "count speed in 3\n"
	    "count speed out 3\n"
	    "count speed held 0\n"
	    "count local tx 1		# GW_STATUS at 0 only\n"));
}

/*
 * The frames the processes read through the app channel and the frames
 * they send are not forwarded: HAND_WHEEL stays off 10BASE-T1S, and
 * BODY_STATUS, LIGHT_CMD and VENT_CMD stay off CAN. Nor is the speed
 * sent back to CAN.
 */
static void
test_app_frames_not_routed(void)
{
	T_ASSERT(bench_run_file("app frames", LAYERS_CONF,
	    "at 10 can 0x320 fc 18 01 07\n"
	    "at 11 can 0x240 ff 9c 00 07\n"
	    "at 12 t1s 0x130 00 00 ff 50 00 00 28 09\n"
	    "at 13 t1s 0x230 00 00 ff 50 00 0a\n"
	    "at 14 t1s 0x232 64 03\n"
	    "at 15 t1s fd brs " SPEED_40 "\n"
	    "none\n"
	    "count can unrouted 2\n"
	    "count t1s unrouted 4\n"));
}

/* GW_STATUS on both buses; the other bus's loss shows in byte 0. */
static void
test_status(void)
{
	T_ASSERT(bench_run_file("status", LAYERS_CONF,
	    "at 0 status can 03\n"
	    "status t1s 03\n"
	    "at 50 down t1s\n"
	    "at 100 status can 01\n"
	    "nostatus t1s\n"
	    "at 150 up t1s\n"
	    "at 200 status can 03\n"
	    "status t1s 03\n"));
}

/*
 * While the 10BASE-T1S bus is down, the speed is dropped, not kept: the
 * needle gets the next frame after the bus is back.
 */
static void
test_speed_while_t1s_down(void)
{
	T_ASSERT(bench_run_file("t1s down", LAYERS_CONF,
	    "at 10 down t1s\n"
	    "at 20 can fd brs " SPEED_40 "\n"
	    "count speed drop_down 1\n"
	    "at 30 up t1s\n"
	    "none\n"
	    "at 70 can fd brs " SPEED_41 "\n"
	    "expect t1s fd brs " SPEED_41 "\n"));
}

static const struct t_case cases[] = {
	T_CASE(test_speed_to_needle),
	T_CASE(test_app_frames_not_routed),
	T_CASE(test_status),
	T_CASE(test_speed_while_t1s_down),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
