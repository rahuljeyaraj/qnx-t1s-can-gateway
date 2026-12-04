/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the gateway core in gw.c, with a small fake platform: a clock
 * the test sets, a send function that records frames or fails on demand,
 * and a log that keeps the messages. tests/bench.c plays whole scenarios.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "conf.h"
#include "gw.h"
#include "gw_frame.h"
#include "route.h"
#include "t.h"

#define SENT_MAX 16
#define LOG_MAX	 16

static struct fake {
	uint64_t now;
	int fail[GW_BUS_N]; /* errno send returns, or 0 */
	unsigned nsent;
	enum gw_bus bus[SENT_MAX];
	struct gw_frame sent[SENT_MAX];
	unsigned nlog;
	char log[LOG_MAX][256];
} fk;

static int
fake_send(void *arg, enum gw_bus bus, const struct gw_frame *f)
{
	(void)arg;
	if (fk.fail[bus] != 0)
		return (fk.fail[bus]);
	if (T_ASSERT(fk.nsent < SENT_MAX)) {
		fk.bus[fk.nsent] = bus;
		fk.sent[fk.nsent] = *f;
		fk.nsent++;
	}
	return (0);
}

static uint64_t
fake_now(void *arg)
{
	(void)arg;
	return (fk.now);
}

static void
fake_log(void *arg, enum gw_log level, const char *msg)
{
	(void)arg;
	(void)level;
	if (fk.nlog < LOG_MAX)
		snprintf(fk.log[fk.nlog++], sizeof(fk.log[0]), "%s", msg);
}

static const struct gw_env env = { fake_send, fake_now, fake_log, NULL };
static struct gw_conf conf;
static struct gw gw;

/* Starts the core at time 0 with the configuration text. */
static bool
start(const char *text)
{
	memset(&fk, 0, sizeof(fk));
	if (!T_EQ_U32(conf_parse(&conf, text, strlen(text), "t.conf", NULL,
			  NULL),
		0))
		return (false);
	gw_init(&gw, &conf, &env);
	return (true);
}

static void
all_up(void)
{
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_UP);
	gw_bus_state(&gw, GW_BUS_T1S, GW_STATE_UP);
	gw_bus_state(&gw, GW_BUS_LOCAL, GW_STATE_UP);
	fk.nlog = 0;
}

static struct gw_frame
frame(uint32_t id, uint8_t b0)
{
	struct gw_frame f;

	memset(&f, 0, sizeof(f));
	f.id = id;
	f.len = 1;
	f.data[0] = b0;
	return (f);
}

static bool
logged(const char *msg)
{
	unsigned i;

	for (i = 0; i < fk.nlog; i++)
		if (strcmp(fk.log[i], msg) == 0)
			return (true);
	t_diag("not logged: \"%s\"", msg);
	for (i = 0; i < fk.nlog; i++)
		t_diag("log %u: \"%s\"", i, fk.log[i]);
	return (false);
}

#define ROUTE_A "route a\nfrom t1s 0x120\nto can local\nend\n"

static void
test_starts_down(void)
{
	struct gw_frame f = frame(0x120, 1);
	int bus;

	if (!start(ROUTE_A))
		return;
	for (bus = 0; bus < GW_BUS_N; bus++)
		T_EQ_U32(gw.state[bus], GW_STATE_DOWN);
	gw_input(&gw, GW_BUS_T1S, &f, false);
	T_EQ_U32(fk.nsent, 0);
	T_EQ_U32(gw.st[GW_BUS_T1S].rx, 1);
	T_EQ_U32(gw.st[GW_BUS_CAN].drop_down, 1);
	T_EQ_U32(gw.st[GW_BUS_LOCAL].drop_down, 1);
	T_EQ_U32(conf.routes[0].st.drop_down, 2);
	T_EQ_U32(conf.routes[0].st.in, 1);
}

static void
test_routes_to_up_buses(void)
{
	struct gw_frame f = frame(0x120, 1);

	if (!start(ROUTE_A))
		return;
	all_up();
	gw_input(&gw, GW_BUS_T1S, &f, false);
	T_EQ_U32(fk.nsent, 2);
	T_EQ_U32(fk.bus[0], GW_BUS_CAN);
	T_EQ_U32(fk.bus[1], GW_BUS_LOCAL);
	T_EQ_U32(gw.st[GW_BUS_CAN].tx, 1);
	T_EQ_U32(gw.st[GW_BUS_LOCAL].tx, 1);
	T_EQ_U32(conf.routes[0].st.out, 2);

	/* One bus down: the other still gets the frame. */
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_DOWN);
	gw_input(&gw, GW_BUS_T1S, &f, false);
	T_EQ_U32(fk.nsent, 3);
	T_EQ_U32(fk.bus[2], GW_BUS_LOCAL);
	T_EQ_U32(conf.routes[0].st.drop_down, 1);

	/* Error passive still sends. */
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_PASSIVE);
	gw_input(&gw, GW_BUS_T1S, &f, false);
	T_EQ_U32(fk.nsent, 5);
}

/* Nothing dropped while a bus was down is sent when it comes back. */
static void
test_no_replay(void)
{
	struct gw_frame f = frame(0x120, 1);

	if (!start("route a\nfrom t1s 0x120\nto can\nmin_interval 20\nend\n"))
		return;
	all_up();
	gw_input(&gw, GW_BUS_T1S, &f, false);
	fk.now = 5;
	gw_input(&gw, GW_BUS_T1S, &f, false);
	T_ASSERT(conf.routes[0].pending);
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_DOWN);
	fk.now = 20;
	gw_tick(&gw);
	T_EQ_U32(conf.routes[0].st.drop_down, 1);
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_UP);
	fk.now = 1000;
	gw_tick(&gw);
	T_EQ_U32(fk.nsent, 1);
}

static void
test_self_and_unrouted(void)
{
	struct gw_frame f = frame(0x120, 1);
	struct gw_frame g = frame(0x121, 1);

	if (!start(ROUTE_A "log debug\n"))
		return;
	all_up();
	gw_input(&gw, GW_BUS_T1S, &f, true);
	T_EQ_U32(fk.nsent, 0);
	T_EQ_U32(gw.st[GW_BUS_T1S].self, 1);
	T_EQ_U32(conf.routes[0].st.in, 0);

	gw_input(&gw, GW_BUS_T1S, &g, false);
	T_EQ_U32(fk.nsent, 0);
	T_EQ_U32(gw.st[GW_BUS_T1S].unrouted, 1);
	T_EQ_U32(gw.st[GW_BUS_T1S].rx, 2);
	T_ASSERT(logged("t1s: no route for id 0x121"));

	/* Frames never come in on local; a bad bus is ignored. */
	gw_input(&gw, GW_BUS_LOCAL, &f, false);
	T_EQ_U32(gw.st[GW_BUS_LOCAL].unrouted, 1);
	gw_input(&gw, GW_BUS_N, &f, false);
	T_EQ_U32(fk.nsent, 0);
}

static void
test_send_error(void)
{
	struct gw_frame f = frame(0x120, 1);
	char want[128];

	if (!start(ROUTE_A))
		return;
	all_up();
	fk.fail[GW_BUS_CAN] = ENETDOWN;
	gw_input(&gw, GW_BUS_T1S, &f, false);
	gw_input(&gw, GW_BUS_T1S, &f, false);
	T_EQ_U32(gw.st[GW_BUS_CAN].drop_send, 2);
	T_EQ_U32(conf.routes[0].st.drop_send, 2);
	T_EQ_U32(gw.st[GW_BUS_LOCAL].tx, 2);
	/* The state stays: the port decides when a bus is down. */
	T_EQ_U32(gw.state[GW_BUS_CAN], GW_STATE_UP);
	/* A run of the same error is logged once. */
	T_EQ_U32(fk.nlog, 1);
	snprintf(want, sizeof(want), "can: send failed: %s",
	    strerror(ENETDOWN));
	T_ASSERT(logged(want));

	/* After a good send, the next error is logged again. */
	fk.fail[GW_BUS_CAN] = 0;
	gw_input(&gw, GW_BUS_T1S, &f, false);
	fk.fail[GW_BUS_CAN] = ENETDOWN;
	gw_input(&gw, GW_BUS_T1S, &f, false);
	T_EQ_U32(fk.nlog, 2);
	T_EQ_U32(gw.st[GW_BUS_CAN].tx, 1);
}

/*
 * A frame from a local process goes straight to its bus, whatever the
 * routes say, and is counted there; a bus that is down refuses it.
 */
static void
test_send_direct(void)
{
	struct gw_frame f = frame(0x240, 1);

	if (!start(ROUTE_A))
		return;
	T_EQ_U32(gw_send(&gw, GW_BUS_CAN, &f), ENETDOWN);
	T_EQ_U32(gw.st[GW_BUS_CAN].drop_down, 1);
	T_EQ_U32(fk.nsent, 0);

	all_up();
	T_EQ_U32(gw_send(&gw, GW_BUS_CAN, &f), 0);
	f.id = 0x230;
	T_EQ_U32(gw_send(&gw, GW_BUS_T1S, &f), 0);
	T_EQ_U32(fk.nsent, 2);
	T_EQ_U32(fk.bus[0], GW_BUS_CAN);
	T_EQ_U32(fk.sent[0].id, 0x240);
	T_EQ_U32(fk.bus[1], GW_BUS_T1S);
	T_EQ_U32(fk.sent[1].id, 0x230);
	T_EQ_U32(gw.st[GW_BUS_CAN].tx, 1);
	T_EQ_U32(gw.st[GW_BUS_T1S].tx, 1);
	/* No route saw them. */
	T_EQ_U32(conf.routes[0].st.in, 0);

	fk.fail[GW_BUS_CAN] = ENOBUFS;
	T_EQ_U32(gw_send(&gw, GW_BUS_CAN, &f), ENOBUFS);
	T_EQ_U32(gw.st[GW_BUS_CAN].drop_send, 1);
	T_EQ_U32(gw_send(&gw, GW_BUS_N, &f), EINVAL);
}

/* The bus bits follow the bus states; error passive counts as up. */
static void
test_bus_up(void)
{
	if (!start(ROUTE_A))
		return;
	T_EQ_U32(gw_bus_up(&gw), 0);
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_UP);
	T_EQ_U32(gw_bus_up(&gw), GW_STATUS_CAN_UP);
	gw_bus_state(&gw, GW_BUS_T1S, GW_STATE_UP);
	T_EQ_U32(gw_bus_up(&gw), GW_STATUS_CAN_UP | GW_STATUS_T1S_UP);
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_PASSIVE);
	T_EQ_U32(gw_bus_up(&gw), GW_STATUS_CAN_UP | GW_STATUS_T1S_UP);
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_DOWN);
	T_EQ_U32(gw_bus_up(&gw), GW_STATUS_T1S_UP);
	/* The local feed is not a bus of the status frame. */
	gw_bus_state(&gw, GW_BUS_LOCAL, GW_STATE_UP);
	T_EQ_U32(gw_bus_up(&gw), GW_STATUS_T1S_UP);
}

static void
test_state_log(void)
{
	if (!start(ROUTE_A))
		return;
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_UP);
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_UP);
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_PASSIVE);
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_N);
	gw_bus_state(&gw, GW_BUS_N, GW_STATE_UP);
	T_EQ_U32(fk.nlog, 2);
	T_ASSERT(logged("can: down -> up"));
	T_ASSERT(logged("can: up -> error passive"));
	T_ASSERT(strcmp(gw_state_name(GW_STATE_N), "?") == 0);
}

/* Messages below the configured level are not passed on. */
static void
test_log_level(void)
{
	struct gw_frame g = frame(0x121, 1);

	if (!start(ROUTE_A "log error\n"))
		return;
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_UP);
	gw_input(&gw, GW_BUS_T1S, &g, false);
	T_EQ_U32(fk.nlog, 0);
}

static void
test_status(void)
{
	if (!start(ROUTE_A "status_interval 100\n"))
		return;
	T_ASSERT(gw_next_deadline_ms(&gw) == 0);
	/* Every bus down: nothing to send, but the count goes on. */
	gw_tick(&gw);
	T_EQ_U32(fk.nsent, 0);
	T_ASSERT(gw_next_deadline_ms(&gw) == 100);

	all_up();
	fk.now = 100;
	gw_tick(&gw);
	if (!T_EQ_U32(fk.nsent, 3))
		return;
	T_EQ_U32(fk.bus[0], GW_BUS_CAN);
	T_EQ_U32(fk.bus[1], GW_BUS_T1S);
	T_EQ_U32(fk.bus[2], GW_BUS_LOCAL);
	T_EQ_U32(fk.sent[0].id, GW_STATUS_ID);
	T_EQ_U32(fk.sent[0].flags, 0);
	T_EQ_U32(fk.sent[0].len, 2);
	T_EQ_U32(fk.sent[0].data[0], GW_STATUS_CAN_UP | GW_STATUS_T1S_UP);
	T_EQ_U32(fk.sent[0].data[1], 1);
	T_EQ_U32(gw.st[GW_BUS_T1S].tx, 1);

	/* Not before the next period. */
	fk.now = 199;
	gw_tick(&gw);
	T_EQ_U32(fk.nsent, 3);

	/* CAN down: only on the other buses, saying so. */
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_DOWN);
	fk.now = 200;
	gw_tick(&gw);
	T_EQ_U32(fk.nsent, 5);
	T_EQ_U32(fk.bus[3], GW_BUS_T1S);
	T_EQ_U32(fk.sent[3].data[0], GW_STATUS_T1S_UP);
	T_EQ_U32(fk.sent[3].data[1], 2);

	/* Error passive counts as up. */
	gw_bus_state(&gw, GW_BUS_CAN, GW_STATE_PASSIVE);
	fk.now = 300;
	gw_tick(&gw);
	T_EQ_U32(fk.sent[5].data[0], GW_STATUS_CAN_UP | GW_STATUS_T1S_UP);

	/* A failed status send is counted for the bus. */
	fk.fail[GW_BUS_LOCAL] = EIO;
	fk.now = 400;
	gw_tick(&gw);
	T_EQ_U32(gw.st[GW_BUS_LOCAL].drop_send, 1);
	T_EQ_U32(gw.st[GW_BUS_CAN].tx, 3);
}

/* A late wake-up sends one status frame and goes on from then. */
static void
test_status_late(void)
{
	if (!start(ROUTE_A "status_interval 100\n"))
		return;
	all_up();
	gw_tick(&gw);
	T_EQ_U32(fk.nsent, 3);
	fk.now = 350;
	gw_tick(&gw);
	T_EQ_U32(fk.nsent, 6);
	T_ASSERT(gw_next_deadline_ms(&gw) == 450);
	/* The counter wraps. */
	gw.status_count = 255;
	fk.now = 450;
	gw_tick(&gw);
	T_EQ_U32(fk.sent[6].data[1], 255);
	fk.now = 550;
	gw_tick(&gw);
	T_EQ_U32(fk.sent[9].data[1], 0);
}

static void
test_deadline(void)
{
	struct gw_frame f = frame(0x120, 1);

	/* No status frame and no route timers: nothing to wake up for. */
	if (!start(ROUTE_A))
		return;
	T_ASSERT(gw_next_deadline_ms(&gw) == UINT64_MAX);
	gw_tick(&gw);
	T_EQ_U32(fk.nsent, 0);

	/* The earlier of the route timers and the status frame. */
	if (!start("status_interval 100\nroute a\nfrom t1s 0x120\nto can\n"
		   "min_interval 30\nend\n"))
		return;
	all_up();
	gw_tick(&gw);
	fk.now = 10;
	gw_input(&gw, GW_BUS_T1S, &f, false);
	gw_input(&gw, GW_BUS_T1S, &f, false);
	T_ASSERT(gw_next_deadline_ms(&gw) == 40);
	fk.now = 40;
	gw_tick(&gw);
	T_ASSERT(gw_next_deadline_ms(&gw) == 100);
}

/* gw_init() restarts the route timers from the current time. */
static void
test_init_resets_routes(void)
{
	if (!start("route a\nfrom t1s 0x120\nto can\ntimeout 500 00\nend\n"))
		return;
	T_ASSERT(gw_next_deadline_ms(&gw) == 500);
	conf.routes[0].st.in = 7;
	fk.now = 1000;
	gw_init(&gw, &conf, &env);
	T_ASSERT(gw_next_deadline_ms(&gw) == 1500);
	T_EQ_U32(conf.routes[0].st.in, 0);
}

static void
test_dump(void)
{
	struct gw_frame f = frame(0x120, 1);

	if (!start(ROUTE_A))
		return;
	all_up();
	gw_input(&gw, GW_BUS_T1S, &f, false);
	gw_dump(&gw);
	T_EQ_U32(fk.nlog, GW_BUS_N + 1);
	T_ASSERT(logged("bus can: up, rx 0, self 0, unrouted 0, tx 1, "
			"drop_down 0, drop_send 0"));
	T_ASSERT(logged("bus t1s: up, rx 1, self 0, unrouted 0, tx 0, "
			"drop_down 0, drop_send 0"));
	T_ASSERT(logged("route a: in 1, out 2, held 0, replaced 0, "
			"drop_down 0, drop_len 0, drop_map 0, drop_send 0, "
			"timeouts 0"));
}

static const struct t_case cases[] = {
	T_CASE(test_starts_down),
	T_CASE(test_routes_to_up_buses),
	T_CASE(test_no_replay),
	T_CASE(test_self_and_unrouted),
	T_CASE(test_send_error),
	T_CASE(test_send_direct),
	T_CASE(test_bus_up),
	T_CASE(test_state_log),
	T_CASE(test_log_level),
	T_CASE(test_status),
	T_CASE(test_status_late),
	T_CASE(test_deadline),
	T_CASE(test_init_resets_routes),
	T_CASE(test_dump),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
