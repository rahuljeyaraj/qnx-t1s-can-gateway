/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The demo scenarios, played on the fake two-bus bench (bench.h) with
 * config/demo.conf.example: the wiper and speed rules, the rate limit,
 * the timeout, bus loss, our own frames, and frames no route takes.
 *
 * The demo PDUs are this project's own catalogue: CABIN_STALK 0x120
 * (byte 0 stalk position, byte 1 counter), WIPER_CMD 0x220, CHASSIS_SPEED
 * 0x330 (16 bytes) and GW_STATUS 0x7f0. The demo file sends GW_STATUS
 * every 100 ms, holds the stalk route to one frame per 20 ms with a
 * 500 ms timeout, and the speed route to one per 50 ms.
 */

#include <stdbool.h>

#include "bench.h"
#include "t.h"

/*
 * A stalk change goes to CAN as WIPER_CMD in CAN FD with bit rate
 * switching, and back to 10BASE-T1S as a classic frame, once each.
 */
static void
test_stalk_to_wiper(void)
{
	T_ASSERT(bench_run("stalk", NULL,
	    "at 10 t1s 0x120 00 01\n"
	    "expect can fd brs 0x220 00 01\n"
	    "expect t1s 0x220 00 01\n"
	    "at 50 t1s 0x120 03 02\n"
	    "expect can fd brs 0x220 03 02\n"
	    "expect t1s 0x220 03 02\n"
	    "count stalk in 2\n"
	    "count stalk out 4\n"
	    "count can tx 3		# and GW_STATUS at 0\n"
	    "status can 03\n"
	    "status t1s 03\n"));
}

/*
 * A burst inside the minimum interval: only the newest value goes out,
 * when the interval ends.
 */
static void
test_stalk_burst(void)
{
	T_ASSERT(bench_run("burst", NULL,
	    "at 10 t1s 0x120 01 01\n"
	    "expect can fd brs 0x220 01 01\n"
	    "expect t1s 0x220 01 01\n"
	    "at 15 t1s 0x120 02 02\n"
	    "at 20 t1s 0x120 03 03\n"
	    "at 25 t1s 0x120 02 04\n"
	    "at 29 none\n"
	    "at 30 expect can fd brs 0x220 02 04\n"
	    "expect t1s 0x220 02 04\n"
	    "count stalk held 3\n"
	    "count stalk replaced 2\n"
	    "count stalk out 4\n"
	    "at 200 none\n"));
}

/*
 * A silent stalk: one park frame after the timeout, also when the stalk
 * was never heard; then normal again.
 */
static void
test_stalk_timeout(void)
{
	T_ASSERT(bench_run("timeout", NULL,
	    "at 499 none\n"
	    "at 500 expect can fd brs 0x220 00 00\n"
	    "expect t1s 0x220 00 00\n"
	    "at 600 t1s 0x120 02 05\n"
	    "expect can fd brs 0x220 02 05\n"
	    "expect t1s 0x220 02 05\n"
	    "at 1099 none\n"
	    "at 1100 expect can fd brs 0x220 00 00\n"
	    "expect t1s 0x220 00 00\n"
	    "at 5000 none\n"
	    "count stalk timeouts 2\n"
	    "at 5010 t1s 0x120 01 06\n"
	    "expect can fd brs 0x220 01 06\n"
	    "expect t1s 0x220 01 06\n"));
}

/*
 * Speed from CAN goes to 10BASE-T1S and the local feed unchanged, at
 * most once per interval.
 */
static void
test_speed(void)
{
	T_ASSERT(bench_run("speed", NULL,
	    "at 10 can fd brs 0x330 01 f4 02 00 03 00 00 00 00 00 00 00 00 "
	    "00 00 00\n"
	    "expect t1s fd brs 0x330 01 f4 02 00 03 00 00 00 00 00 00 00 00 "
	    "00 00 00\n"
	    "expect local fd brs 0x330 01 f4 02 00 03 00 00 00 00 00 00 00 "
	    "00 00 00 00\n"
	    "at 30 can fd brs 0x330 01 f5 02 01 04 00 00 00 00 00 00 00 00 "
	    "00 00 00\n"
	    "at 59 none\n"
	    "at 60 expect t1s fd brs 0x330 01 f5 02 01 04 00 00 00 00 00 00 "
	    "00 00 00 00 00\n"
	    "expect local fd brs 0x330 01 f5 02 01 04 00 00 00 00 00 00 00 "
	    "00 00 00 00\n"
	    "count speed in 2\n"
	    "count speed out 4\n"
	    "count local tx 3		# and GW_STATUS at 0\n"));
}

/*
 * CAN goes down: the stalk still reaches the cabin node, frames for CAN
 * are counted and dropped, GW_STATUS on 10BASE-T1S says CAN is down, and
 * nothing is replayed when CAN comes back.
 */
static void
test_can_down(void)
{
	T_ASSERT(bench_run("can down", NULL,
	    "at 0 status can 03\n"
	    "status t1s 03\n"
	    "at 10 down can\n"
	    "at 20 t1s 0x120 01 01\n"
	    "expect t1s 0x220 01 01\n"
	    "count stalk drop_down 1\n"
	    "count can drop_down 1\n"
	    "at 100 status t1s 02\n"
	    "nostatus can\n"
	    "at 150 t1s 0x120 02 02\n"
	    "expect t1s 0x220 02 02\n"
	    "at 199 status local 02\n"
	    "at 200 up can\n"
	    "none\n"
	    "count stalk drop_down 2\n"
	    "count speed in 0\n"
	    "at 300 status can 03\n"
	    "status t1s 03\n"
	    "at 310 t1s 0x120 03 03\n"
	    "expect can fd brs 0x220 03 03\n"
	    "expect t1s 0x220 03 03\n"
	    "count stalk drop_down 2\n"));
}

/*
 * 10BASE-T1S goes down: the stalk is silent, so the chassis node gets the
 * park frame; speed frames for 10BASE-T1S are dropped, the local feed
 * still gets them.
 */
static void
test_t1s_down(void)
{
	T_ASSERT(bench_run("t1s down", NULL,
	    "at 0 status t1s 03\n"
	    "at 10 t1s 0x120 02 01\n"
	    "expect can fd brs 0x220 02 01\n"
	    "expect t1s 0x220 02 01\n"
	    "at 20 down t1s\n"
	    "at 100 status can 01\n"
	    "nostatus t1s\n"
	    "at 110 can fd 0x330 00 64 00 00 01 00 00 00 00 00 00 00 00 00 "
	    "00 00\n"
	    "expect local fd 0x330 00 64 00 00 01 00 00 00 00 00 00 00 00 00 "
	    "00 00\n"
	    "count speed drop_down 1\n"
	    "at 510 expect can fd brs 0x220 00 00\n"
	    "count stalk drop_down 1\n"));
}

/*
 * Our own frames, seen again on the shared 10BASE-T1S medium, are
 * ignored; so is WIPER_CMD from another station, as no route takes it.
 */
static void
test_own_frames(void)
{
	T_ASSERT(bench_run("self", NULL,
	    "at 10 t1s self 0x120 01 01\n"
	    "t1s self 0x220 01 01\n"
	    "none\n"
	    "count t1s self 2\n"
	    "count t1s rx 2\n"
	    "count stalk in 0\n"
	    "at 20 t1s 0x220 01 01\n"
	    "none\n"
	    "count t1s unrouted 1\n"));
}

/* Frames that match no route are counted and go nowhere. */
static void
test_unrouted(void)
{
	T_ASSERT(bench_run("unrouted", NULL,
	    "at 10 t1s 0x121 01 01\n"
	    "t1s eff 0x120 01 01\n"
	    "can 0x331 00\n"
	    "can 0x120 01 01\n"
	    "none\n"
	    "count t1s unrouted 2\n"
	    "count can unrouted 2\n"
	    "count stalk in 0\n"));
}

/* A stalk value outside the map is dropped and counted. */
static void
test_stalk_out_of_map(void)
{
	T_ASSERT(bench_run("map", NULL,
	    "at 10 t1s 0x120 07 01\n"
	    "t1s 0x120\n"
	    "none\n"
	    "count stalk in 2\n"
	    "count stalk drop_map 2\n"));
}

/*
 * A CAN FD frame longer than 8 bytes cannot go to CAN as a classic
 * frame: it is dropped there and counted, never cut.
 */
static void
test_fd_to_classic(void)
{
	T_ASSERT(bench_run("fd to classic",
	    "route diag\n"
	    "from t1s 0x100/0x700\n"
	    "to can local\n"
	    "fd 0\n"
	    "end\n",
	    "at 10 t1s fd brs 0x101 00 01 02 03 04 05 06 07 08 09 0a 0b\n"
	    "expect local fd brs 0x101 00 01 02 03 04 05 06 07 08 09 0a 0b\n"
	    "count diag drop_len 1\n"
	    "at 20 t1s fd brs 0x102 00 01 02 03 04 05 06 07\n"
	    "expect can 0x102 00 01 02 03 04 05 06 07\n"
	    "expect local fd brs 0x102 00 01 02 03 04 05 06 07\n"
	    "count diag drop_len 1\n"
	    "count diag out 3\n"));
}

/* CAN error passive still routes, and GW_STATUS counts it as up. */
static void
test_can_passive(void)
{
	T_ASSERT(bench_run("passive", NULL,
	    "at 10 passive can\n"
	    "t1s 0x120 01 01\n"
	    "expect can fd brs 0x220 01 01\n"
	    "expect t1s 0x220 01 01\n"
	    "at 100 status can 03\n"));
}

/*
 * CAN goes down and comes back while a stalk frame is held for the
 * minimum interval: the held frame is the newest value, so it goes out to
 * both buses when the interval ends.
 */
static void
test_flap_while_held(void)
{
	T_ASSERT(bench_run("flap while held", NULL,
	    "at 10 t1s 0x120 01 01\n"
	    "expect can fd brs 0x220 01 01\n"
	    "expect t1s 0x220 01 01\n"
	    "at 15 t1s 0x120 02 02\n"
	    "at 18 down can\n"
	    "at 22 up can\n"
	    "at 29 none\n"
	    "at 30 expect can fd brs 0x220 02 02\n"
	    "expect t1s 0x220 02 02\n"
	    "count stalk held 1\n"
	    "count stalk drop_down 0\n"
	    "count can drop_down 0\n"));
}

/*
 * CAN is down when a held frame is released: it goes to 10BASE-T1S only,
 * and is counted and dropped for CAN, not sent when CAN comes back.
 */
static void
test_down_at_release(void)
{
	T_ASSERT(bench_run("down at release", NULL,
	    "at 10 t1s 0x120 01 01\n"
	    "expect can fd brs 0x220 01 01\n"
	    "expect t1s 0x220 01 01\n"
	    "at 15 t1s 0x120 02 02\n"
	    "at 20 down can\n"
	    "at 30 expect t1s 0x220 02 02\n"
	    "count stalk drop_down 1\n"
	    "count can drop_down 1\n"
	    "at 40 up can\n"
	    "at 99 none\n"
	    "count stalk out 3\n"
	    "count can tx 2		# and GW_STATUS at 0\n"));
}

/*
 * The stalk goes quiet while CAN is down: the park frame goes to
 * 10BASE-T1S only and is not sent again when CAN comes back; the next
 * stalk frame reaches both buses as usual.
 */
static void
test_timeout_while_down(void)
{
	T_ASSERT(bench_run("timeout while down", NULL,
	    "at 100 down can\n"
	    "at 499 none\n"
	    "at 500 expect t1s 0x220 00 00\n"
	    "count stalk timeouts 1\n"
	    "count stalk drop_down 1\n"
	    "count can drop_down 1\n"
	    "at 600 up can\n"
	    "at 1200 none\n"
	    "count stalk timeouts 1\n"
	    "count stalk drop_down 1\n"
	    "at 1210 t1s 0x120 01 01\n"
	    "expect can fd brs 0x220 01 01\n"
	    "expect t1s 0x220 01 01\n"));
}

/* With both buses down, the park frame is dropped for each of them. */
static void
test_timeout_both_down(void)
{
	T_ASSERT(bench_run("timeout both down", NULL,
	    "at 100 down can\n"
	    "down t1s\n"
	    "at 500 none\n"
	    "count stalk timeouts 1\n"
	    "count stalk drop_down 2\n"
	    "count can drop_down 1\n"
	    "count t1s drop_down 1\n"
	    "count stalk out 0\n"));
}

/*
 * GW_STATUS byte 0 follows the buses through every combination, and goes
 * only to the buses that are up; the local feed gets it throughout.
 */
static void
test_status_bits(void)
{
	T_ASSERT(bench_run("status bits", NULL,
	    "at 0 status can 03\n"
	    "status t1s 03\n"
	    "status local 03\n"
	    "at 10 down t1s\n"
	    "at 100 status can 01\n"
	    "nostatus t1s\n"
	    "status local 01\n"
	    "at 110 down can\n"
	    "at 200 nostatus can\n"
	    "nostatus t1s\n"
	    "status local 00\n"
	    "at 210 up t1s\n"
	    "at 300 status t1s 02\n"
	    "nostatus can\n"
	    "status local 02\n"
	    "at 310 up can\n"
	    "at 400 status can 03\n"
	    "status t1s 03\n"
	    "status local 03\n"));
}

/*
 * CAN goes down and up twice: each frame for CAN while it is down is
 * counted once, for the bus and for the route; nothing else is lost.
 */
static void
test_flap_counters(void)
{
	T_ASSERT(bench_run("flap counters", NULL,
	    "at 10 down can\n"
	    "at 20 t1s 0x120 01 01\n"
	    "expect t1s 0x220 01 01\n"
	    "at 30 up can\n"
	    "at 40 down can\n"
	    "at 50 t1s 0x120 02 02\n"
	    "expect t1s 0x220 02 02\n"
	    "at 60 up can\n"
	    "at 70 t1s 0x120 03 03\n"
	    "expect can fd brs 0x220 03 03\n"
	    "expect t1s 0x220 03 03\n"
	    "count stalk in 3\n"
	    "count stalk out 4\n"
	    "count stalk drop_down 2\n"
	    "count stalk drop_send 0\n"
	    "count can drop_down 2\n"
	    "count can tx 2		# and GW_STATUS at 0\n"
	    "count t1s tx 4		# and GW_STATUS at 0\n"
	    "count t1s rx 3\n"));
}

static const struct t_case cases[] = {
	T_CASE(test_stalk_to_wiper),
	T_CASE(test_stalk_burst),
	T_CASE(test_stalk_timeout),
	T_CASE(test_speed),
	T_CASE(test_can_down),
	T_CASE(test_t1s_down),
	T_CASE(test_own_frames),
	T_CASE(test_unrouted),
	T_CASE(test_stalk_out_of_map),
	T_CASE(test_fd_to_classic),
	T_CASE(test_can_passive),
	T_CASE(test_flap_while_held),
	T_CASE(test_down_at_release),
	T_CASE(test_timeout_while_down),
	T_CASE(test_timeout_both_down),
	T_CASE(test_status_bits),
	T_CASE(test_flap_counters),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
