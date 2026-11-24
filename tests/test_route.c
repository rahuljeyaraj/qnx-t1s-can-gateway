/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the routing table in route.c: matching by mask and identifier
 * format, the first match per destination, identifier and CAN format
 * changes, the byte map, the minimum interval with last-is-best, the
 * timeout frame, and the next deadline.
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "gw_frame.h"
#include "route.h"
#include "t.h"

#define OUT_MAX 8

/* The frames the routing functions handed to collect(). */
struct out {
	unsigned n;
	struct gw_route *r[OUT_MAX];
	enum gw_bus bus[OUT_MAX];
	struct gw_frame f[OUT_MAX];
};

static void
collect(void *arg, struct gw_route *r, enum gw_bus bus,
    const struct gw_frame *f)
{
	struct out *o = arg;

	if (!T_ASSERT(o->n < OUT_MAX))
		return;
	o->r[o->n] = r;
	o->bus[o->n] = bus;
	o->f[o->n] = *f;
	o->n++;
}

/* A route from "from" matching id/mask, with nothing changed. */
static struct gw_route
mk(const char *name, enum gw_bus from, uint32_t id, uint32_t mask, uint8_t to)
{
	struct gw_route r;

	memset(&r, 0, sizeof(r));
	strcpy(r.name, name);
	r.from = from;
	r.match_id = id;
	r.mask = mask;
	r.to = to;
	r.out_id = ROUTE_KEEP;
	r.out_fd = ROUTE_KEEP;
	r.out_brs = ROUTE_KEEP;
	return (r);
}

/* A frame with len payload bytes given as int arguments. */
static struct gw_frame
fr(uint32_t id, uint8_t flags, uint8_t len, ...)
{
	struct gw_frame f;
	va_list ap;
	unsigned i;

	memset(&f, 0, sizeof(f));
	f.id = id;
	f.flags = flags;
	f.len = len;
	va_start(ap, len);
	for (i = 0; i < len && i < GW_MAX_DATA; i++)
		f.data[i] = (uint8_t)va_arg(ap, int);
	va_end(ap);
	return (f);
}

/* A frame of len bytes 0, 1, 2, ... */
static struct gw_frame
fr_n(uint32_t id, uint8_t flags, uint8_t len)
{
	struct gw_frame f;
	unsigned i;

	memset(&f, 0, sizeof(f));
	f.id = id;
	f.flags = flags;
	f.len = len;
	for (i = 0; i < len; i++)
		f.data[i] = (uint8_t)i;
	return (f);
}

/* Output i went to bus with this id, flags and payload. */
static void
check_out(const struct out *o, unsigned i, enum gw_bus bus,
    const struct gw_frame *want)
{
	if (!T_ASSERT(i < o->n)) {
		t_diag("output %u missing; %u frames out", i, o->n);
		return;
	}
	T_EQ_U32(o->bus[i], bus);
	T_EQ_U32(o->f[i].id, want->id);
	T_EQ_U32(o->f[i].flags, want->flags);
	if (T_EQ_U32(o->f[i].len, want->len))
		T_EQ_BYTES(o->f[i].data, want->data, want->len);
}

static void
test_match(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x120, 0x7f0,
	    ROUTE_TO(GW_BUS_CAN));
	struct gw_frame f;

	f = fr(0x12f, 0, 0);
	T_ASSERT(route_match(&r, GW_BUS_T1S, &f));
	f = fr(0x130, 0, 0);
	T_ASSERT(!route_match(&r, GW_BUS_T1S, &f));
	/* Wrong bus. */
	f = fr(0x120, 0, 0);
	T_ASSERT(!route_match(&r, GW_BUS_CAN, &f));
	/* An 11-bit route never matches a 29-bit identifier. */
	f = fr(0x120, GW_F_EFF, 0);
	T_ASSERT(!route_match(&r, GW_BUS_T1S, &f));

	r = mk("r", GW_BUS_CAN, 0x18daf100, 0x1fffff00, ROUTE_TO(GW_BUS_T1S));
	r.eff = true;
	f = fr(0x18daf110, GW_F_EFF, 0);
	T_ASSERT(route_match(&r, GW_BUS_CAN, &f));
	f = fr(0x100, 0, 0);
	T_ASSERT(!route_match(&r, GW_BUS_CAN, &f));
	/* Remote frames match like data frames. */
	f = fr(0x18daf1ff, GW_F_EFF | GW_F_RTR, 0);
	T_ASSERT(route_match(&r, GW_BUS_CAN, &f));
}

static void
test_unrouted(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x120, 0x7ff,
	    ROUTE_TO(GW_BUS_CAN));
	struct gw_frame f = fr(0x121, 0, 1, 5);
	struct out o = { 0 };

	route_reset(&r, 1, 0);
	T_EQ_U32(route_input(&r, 1, GW_BUS_T1S, &f, 0, collect, &o), 0);
	T_EQ_U32(o.n, 0);
	T_EQ_U32(r.st.in, 0);
}

static void
test_pass_through(void)
{
	struct gw_route r = mk("r", GW_BUS_CAN, 0x330, 0x7ff,
	    ROUTE_TO(GW_BUS_T1S) | ROUTE_TO(GW_BUS_LOCAL));
	struct gw_frame f = fr_n(0x330, GW_F_FD | GW_F_BRS, 16);
	struct out o = { 0 };

	route_reset(&r, 1, 0);
	T_EQ_U32(route_input(&r, 1, GW_BUS_CAN, &f, 5, collect, &o), 1);
	T_EQ_U32(o.n, 2);
	check_out(&o, 0, GW_BUS_T1S, &f);
	check_out(&o, 1, GW_BUS_LOCAL, &f);
	T_ASSERT(o.r[0] == &r);
	T_EQ_U32(r.st.in, 1);
	T_EQ_U32((uint32_t)r.last_in_ms, 5);
}

/*
 * For each destination, the first matching route that sends there takes
 * the frame; a later route still gets the destinations left over.
 */
static void
test_first_match_per_destination(void)
{
	struct gw_route rt[3];
	struct gw_frame f = fr(0x120, 0, 1, 9);
	struct out o = { 0 };

	rt[0] = mk("a", GW_BUS_T1S, 0x120, 0x7ff, ROUTE_TO(GW_BUS_CAN));
	rt[1] = mk("b", GW_BUS_T1S, 0x100, 0x700,
	    ROUTE_TO(GW_BUS_CAN) | ROUTE_TO(GW_BUS_LOCAL));
	rt[2] = mk("c", GW_BUS_T1S, 0x000, 0x000, ROUTE_TO(GW_BUS_LOCAL));
	rt[0].out_id = 0x220;
	route_reset(rt, 3, 0);

	T_EQ_U32(route_input(rt, 3, GW_BUS_T1S, &f, 0, collect, &o), 2);
	T_EQ_U32(o.n, 2);
	T_ASSERT(o.r[0] == &rt[0] && o.bus[0] == GW_BUS_CAN);
	T_EQ_U32(o.f[0].id, 0x220);
	T_ASSERT(o.r[1] == &rt[1] && o.bus[1] == GW_BUS_LOCAL);
	T_EQ_U32(o.f[1].id, 0x120);
	T_EQ_U32(rt[2].st.in, 0);
}

/* fd and brs change only the copy sent on CAN. */
static void
test_can_format_only_on_can(void)
{
	struct gw_route r = mk("stalk", GW_BUS_T1S, 0x120, 0x7ff,
	    ROUTE_TO(GW_BUS_CAN) | ROUTE_TO(GW_BUS_T1S));
	struct gw_frame f = fr(0x120, 0, 2, 3, 7);
	struct gw_frame want;
	struct out o = { 0 };

	r.out_id = 0x220;
	r.out_fd = 1;
	r.out_brs = 1;
	route_reset(&r, 1, 0);
	route_input(&r, 1, GW_BUS_T1S, &f, 0, collect, &o);
	T_EQ_U32(o.n, 2);
	want = fr(0x220, GW_F_FD | GW_F_BRS, 2, 3, 7);
	check_out(&o, 0, GW_BUS_CAN, &want);
	want = fr(0x220, 0, 2, 3, 7);
	check_out(&o, 1, GW_BUS_T1S, &want);
}

static void
test_fd_to_classic(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x100, 0x700,
	    ROUTE_TO(GW_BUS_CAN) | ROUTE_TO(GW_BUS_LOCAL));
	struct gw_frame f, want;
	struct out o = { 0 };

	r.out_fd = 0;
	route_reset(&r, 1, 0);

	/* Up to 8 bytes: becomes classic, and BRS and ESI go with FD. */
	f = fr_n(0x101, GW_F_FD | GW_F_BRS | GW_F_ESI, 8);
	route_input(&r, 1, GW_BUS_T1S, &f, 0, collect, &o);
	T_EQ_U32(o.n, 2);
	want = fr_n(0x101, 0, 8);
	check_out(&o, 0, GW_BUS_CAN, &want);
	check_out(&o, 1, GW_BUS_LOCAL, &f);

	/* Longer: dropped on CAN and counted, never cut; LOCAL gets it. */
	o.n = 0;
	f = fr_n(0x102, GW_F_FD, 12);
	route_input(&r, 1, GW_BUS_T1S, &f, 1, collect, &o);
	T_EQ_U32(o.n, 1);
	check_out(&o, 0, GW_BUS_LOCAL, &f);
	T_EQ_U32(r.st.drop_len, 1);
	T_EQ_U32(r.st.in, 2);

	/* A classic frame passes unchanged. */
	o.n = 0;
	f = fr(0x103, GW_F_RTR, 0);
	route_input(&r, 1, GW_BUS_T1S, &f, 2, collect, &o);
	check_out(&o, 0, GW_BUS_CAN, &f);
}

static void
test_classic_to_fd(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x100, 0x700,
	    ROUTE_TO(GW_BUS_CAN));
	struct gw_frame f, want;
	struct out o = { 0 };

	r.out_fd = 1;
	route_reset(&r, 1, 0);

	f = fr_n(0x101, 0, 8);
	route_input(&r, 1, GW_BUS_T1S, &f, 0, collect, &o);
	want = fr_n(0x101, GW_F_FD, 8);
	check_out(&o, 0, GW_BUS_CAN, &want);

	/* A CAN FD frame stays as it is. */
	o.n = 0;
	f = fr_n(0x101, GW_F_FD | GW_F_BRS, 64);
	route_input(&r, 1, GW_BUS_T1S, &f, 0, collect, &o);
	check_out(&o, 0, GW_BUS_CAN, &f);

	/* CAN FD has no remote frames. */
	o.n = 0;
	f = fr(0x102, GW_F_RTR, 0);
	route_input(&r, 1, GW_BUS_T1S, &f, 1, collect, &o);
	T_EQ_U32(o.n, 0);
	T_EQ_U32(r.st.drop_len, 1);
}

static void
test_brs(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x100, 0x700,
	    ROUTE_TO(GW_BUS_CAN));
	struct gw_frame f, want;
	struct out o = { 0 };

	r.out_brs = 0;
	route_reset(&r, 1, 0);
	f = fr_n(0x101, GW_F_FD | GW_F_BRS, 12);
	route_input(&r, 1, GW_BUS_T1S, &f, 0, collect, &o);
	want = fr_n(0x101, GW_F_FD, 12);
	check_out(&o, 0, GW_BUS_CAN, &want);

	/* brs never turns a classic frame into an invalid one. */
	o.n = 0;
	r.out_brs = 1;
	f = fr_n(0x102, 0, 4);
	route_input(&r, 1, GW_BUS_T1S, &f, 1, collect, &o);
	check_out(&o, 0, GW_BUS_CAN, &f);
}

static void
test_map(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x120, 0x7ff,
	    ROUTE_TO(GW_BUS_CAN));
	struct gw_frame f, want;
	struct out o = { 0 };

	r.map_byte = 1;
	r.map_n = 2;
	r.map_from[0] = 1;
	r.map_to[0] = 10;
	r.map_from[1] = 2;
	r.map_to[1] = 20;
	route_reset(&r, 1, 0);

	f = fr(0x120, 0, 3, 0xaa, 2, 0xbb);
	route_input(&r, 1, GW_BUS_T1S, &f, 0, collect, &o);
	want = fr(0x120, 0, 3, 0xaa, 20, 0xbb);
	check_out(&o, 0, GW_BUS_CAN, &want);

	/* A value not in the map, and a frame without the byte. */
	o.n = 0;
	f = fr(0x120, 0, 2, 0xaa, 3);
	route_input(&r, 1, GW_BUS_T1S, &f, 1, collect, &o);
	f = fr(0x120, 0, 1, 1);
	route_input(&r, 1, GW_BUS_T1S, &f, 2, collect, &o);
	T_EQ_U32(o.n, 0);
	T_EQ_U32(r.st.drop_map, 2);
	T_EQ_U32(r.st.in, 3);
}

static void
test_min_interval(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x120, 0x7ff,
	    ROUTE_TO(GW_BUS_CAN));
	struct gw_frame f;
	struct out o = { 0 };

	r.min_interval_ms = 20;
	route_reset(&r, 1, 100);
	T_ASSERT(route_next_deadline(&r, 1) == UINT64_MAX);

	/* The first frame goes at once. */
	f = fr(0x120, 0, 1, 1);
	route_input(&r, 1, GW_BUS_T1S, &f, 100, collect, &o);
	T_EQ_U32(o.n, 1);

	/* A burst inside the interval: only the newest is kept. */
	f = fr(0x120, 0, 1, 2);
	route_input(&r, 1, GW_BUS_T1S, &f, 105, collect, &o);
	f = fr(0x120, 0, 1, 3);
	route_input(&r, 1, GW_BUS_T1S, &f, 110, collect, &o);
	T_EQ_U32(o.n, 1);
	T_EQ_U32(r.st.held, 2);
	T_EQ_U32(r.st.replaced, 1);
	T_ASSERT(route_next_deadline(&r, 1) == 120);

	route_tick(&r, 1, 119, collect, &o);
	T_EQ_U32(o.n, 1);
	route_tick(&r, 1, 120, collect, &o);
	T_EQ_U32(o.n, 2);
	T_EQ_U32(o.f[1].data[0], 3);
	T_ASSERT(!r.pending);
	/* The release starts a new interval. */
	T_ASSERT(r.next_out_ms == 140);
	route_tick(&r, 1, 200, collect, &o);
	T_EQ_U32(o.n, 2);
}

/*
 * A frame arriving after the interval, before the tick released the held
 * one, goes out at once and the older held frame is dropped.
 */
static void
test_min_interval_late_tick(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x120, 0x7ff,
	    ROUTE_TO(GW_BUS_CAN));
	struct gw_frame f;
	struct out o = { 0 };

	r.min_interval_ms = 20;
	route_reset(&r, 1, 0);
	f = fr(0x120, 0, 1, 1);
	route_input(&r, 1, GW_BUS_T1S, &f, 0, collect, &o);
	f = fr(0x120, 0, 1, 2);
	route_input(&r, 1, GW_BUS_T1S, &f, 10, collect, &o);
	f = fr(0x120, 0, 1, 3);
	route_input(&r, 1, GW_BUS_T1S, &f, 25, collect, &o);
	T_EQ_U32(o.n, 2);
	T_EQ_U32(o.f[1].data[0], 3);
	T_EQ_U32(r.st.replaced, 1);
	route_tick(&r, 1, 50, collect, &o);
	T_EQ_U32(o.n, 2);
}

static void
test_timeout(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x120, 0x7ff,
	    ROUTE_TO(GW_BUS_CAN) | ROUTE_TO(GW_BUS_T1S));
	struct gw_frame f, want;
	struct out o = { 0 };

	r.out_id = 0x220;
	r.out_fd = 1;
	r.timeout_ms = 500;
	r.timeout_frame = fr(0x220, 0, 2, 0, 0);
	route_reset(&r, 1, 1000);

	/* Counted from the reset: a source never heard still times out. */
	T_ASSERT(route_next_deadline(&r, 1) == 1500);
	route_tick(&r, 1, 1499, collect, &o);
	T_EQ_U32(o.n, 0);
	route_tick(&r, 1, 1500, collect, &o);
	T_EQ_U32(o.n, 2);
	want = fr(0x220, GW_F_FD, 2, 0, 0);
	check_out(&o, 0, GW_BUS_CAN, &want);
	check_out(&o, 1, GW_BUS_T1S, &r.timeout_frame);
	T_EQ_U32(r.st.timeouts, 1);

	/* Once only. */
	T_ASSERT(route_next_deadline(&r, 1) == UINT64_MAX);
	route_tick(&r, 1, 5000, collect, &o);
	T_EQ_U32(o.n, 2);

	/* Input clears it, and the next quiet spell sends it again. */
	f = fr(0x120, 0, 2, 3, 1);
	route_input(&r, 1, GW_BUS_T1S, &f, 6000, collect, &o);
	T_EQ_U32(o.n, 4);
	T_ASSERT(route_next_deadline(&r, 1) == 6500);
	route_tick(&r, 1, 6500, collect, &o);
	T_EQ_U32(o.n, 6);
	T_EQ_U32(r.st.timeouts, 2);
}

/* The earliest of the held release and the timeout. */
static void
test_next_deadline(void)
{
	struct gw_route rt[2];
	struct gw_frame f = fr(0x120, 0, 1, 1);
	struct out o = { 0 };

	rt[0] = mk("a", GW_BUS_T1S, 0x120, 0x7ff, ROUTE_TO(GW_BUS_CAN));
	rt[1] = mk("b", GW_BUS_CAN, 0x330, 0x7ff, ROUTE_TO(GW_BUS_T1S));
	rt[0].min_interval_ms = 20;
	rt[1].timeout_ms = 100;
	route_reset(rt, 2, 0);
	T_ASSERT(route_next_deadline(rt, 2) == 100);
	route_input(rt, 2, GW_BUS_T1S, &f, 50, collect, &o);
	route_input(rt, 2, GW_BUS_T1S, &f, 60, collect, &o);
	T_ASSERT(route_next_deadline(rt, 2) == 70);
	route_tick(rt, 2, 70, collect, &o);
	T_EQ_U32(o.n, 2);
	T_ASSERT(route_next_deadline(rt, 2) == 100);
	T_ASSERT(route_next_deadline(rt, 0) == UINT64_MAX);

	/* Two held frames: the earlier release counts. */
	rt[1] = mk("b", GW_BUS_CAN, 0x330, 0x7ff, ROUTE_TO(GW_BUS_T1S));
	rt[1].min_interval_ms = 50;
	route_reset(rt, 2, 0);
	f = fr(0x330, 0, 1, 1);
	route_input(rt, 2, GW_BUS_CAN, &f, 0, collect, &o);
	route_input(rt, 2, GW_BUS_CAN, &f, 1, collect, &o);
	f = fr(0x120, 0, 1, 1);
	route_input(rt, 2, GW_BUS_T1S, &f, 10, collect, &o);
	route_input(rt, 2, GW_BUS_T1S, &f, 11, collect, &o);
	T_ASSERT(route_next_deadline(rt, 2) == 30);
	rt[0].pending = false;
	T_ASSERT(route_next_deadline(rt, 2) == 50);
}

static void
test_reset_clears_stats(void)
{
	struct gw_route r = mk("r", GW_BUS_T1S, 0x120, 0x7ff,
	    ROUTE_TO(GW_BUS_CAN));
	struct gw_frame f = fr(0x120, 0, 1, 1);
	struct out o = { 0 };

	r.min_interval_ms = 20;
	route_reset(&r, 1, 0);
	route_input(&r, 1, GW_BUS_T1S, &f, 0, collect, &o);
	route_input(&r, 1, GW_BUS_T1S, &f, 1, collect, &o);
	T_ASSERT(r.pending);
	route_reset(&r, 1, 10);
	T_ASSERT(!r.pending);
	T_EQ_U32(r.st.in, 0);
	T_EQ_U32(r.st.held, 0);
	/* The interval restarts too: the next frame goes at once. */
	route_input(&r, 1, GW_BUS_T1S, &f, 10, collect, &o);
	T_EQ_U32(o.n, 2);
}

static const struct t_case cases[] = {
	T_CASE(test_match),
	T_CASE(test_unrouted),
	T_CASE(test_pass_through),
	T_CASE(test_first_match_per_destination),
	T_CASE(test_can_format_only_on_can),
	T_CASE(test_fd_to_classic),
	T_CASE(test_classic_to_fd),
	T_CASE(test_brs),
	T_CASE(test_map),
	T_CASE(test_min_interval),
	T_CASE(test_min_interval_late_tick),
	T_CASE(test_timeout),
	T_CASE(test_next_deadline),
	T_CASE(test_reset_clears_stats),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
