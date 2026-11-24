/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The routing table. See route.h for what a route does.
 *
 * The rules follow common gateway practice: routes are one-way, a frame
 * that matches no route is dropped (the table is closed by default), a
 * frame is never cut to fit a smaller format, and a frame that cannot be
 * sent is dropped, not queued or retried, so that a bus that comes back
 * never receives stale values.
 *
 * Portable C99: standard headers only.
 */

#include <stdbool.h>
#include <stdint.h>

#include "gw_frame.h"
#include "route.h"

/*
 * Clears the state and statistics of every route, as at start-up. now
 * starts each route's timeout, so a source that is never heard from
 * still gets its timeout frame.
 */
void
route_reset(struct gw_route *routes, unsigned n, uint64_t now)
{
	struct gw_route *r;
	unsigned i;

	for (i = 0; i < n; i++) {
		r = &routes[i];
		r->last_in_ms = now;
		r->next_out_ms = now;
		r->pending = false;
		r->timed_out = false;
		r->held_to = 0;
		r->st = (struct gw_route_stats) { 0 };
	}
}

/* Returns true if f, received on bus, matches route r. */
bool
route_match(const struct gw_route *r, enum gw_bus bus, const struct gw_frame *f)
{
	if (r->from != bus)
		return (false);
	if (((f->flags & GW_F_EFF) != 0) != r->eff)
		return (false);
	return ((f->id & r->mask) == r->match_id);
}

/*
 * Replaces the value of the mapped byte. Returns false if the frame is
 * too short to hold the byte, or the value is not in the map.
 */
static bool
map_byte(const struct gw_route *r, struct gw_frame *f)
{
	unsigned i;

	if (r->map_byte >= f->len)
		return (false);
	for (i = 0; i < r->map_n; i++) {
		if (f->data[r->map_byte] == r->map_from[i]) {
			f->data[r->map_byte] = r->map_to[i];
			return (true);
		}
	}
	return (false);
}

/*
 * Applies the route's CAN format to a frame about to go out on CAN.
 * Returns false if the frame cannot be expressed in that format: a CAN FD
 * frame longer than 8 bytes cannot become a classic frame (it is never
 * cut), and CAN FD has no remote frames (ISO 11898-1:2015).
 */
static bool
can_format(const struct gw_route *r, struct gw_frame *f)
{
	if (r->out_fd == 0 && (f->flags & GW_F_FD) != 0) {
		if (f->len > GW_MAX_DATA_CLASSIC)
			return (false);
		/* BRS and ESI exist only in the CAN FD format. */
		f->flags &= ~(GW_F_FD | GW_F_BRS | GW_F_ESI);
	} else if (r->out_fd == 1 && (f->flags & GW_F_FD) == 0) {
		if ((f->flags & GW_F_RTR) != 0)
			return (false);
		/* Every classic length, 0 to 8, is also a CAN FD length. */
		f->flags |= GW_F_FD;
	}
	if ((f->flags & GW_F_FD) != 0 && r->out_brs != ROUTE_KEEP) {
		if (r->out_brs != 0)
			f->flags |= GW_F_BRS;
		else
			f->flags &= ~GW_F_BRS;
	}
	return (true);
}

/* Hands f to cb once for each destination in "to". */
static void
send_all(struct gw_route *r, const struct gw_frame *f, uint8_t to, uint64_t now,
    route_send_cb_t *cb, void *arg)
{
	struct gw_frame g;
	int bus;

	r->next_out_ms = now + r->min_interval_ms;
	for (bus = 0; bus < GW_BUS_N; bus++) {
		if ((to & ROUTE_TO(bus)) == 0)
			continue;
		g = *f;
		if (bus == GW_BUS_CAN && !can_format(r, &g)) {
			r->st.drop_len++;
			continue;
		}
		cb(arg, r, (enum gw_bus)bus, &g);
	}
}

/* Routes one matching frame to the destinations "to". */
static void
route_frame(struct gw_route *r, const struct gw_frame *f, uint8_t to,
    uint64_t now, route_send_cb_t *cb, void *arg)
{
	struct gw_frame g;

	r->st.in++;
	r->last_in_ms = now;
	r->timed_out = false;

	g = *f;
	if (r->out_id != ROUTE_KEEP)
		g.id = (uint32_t)r->out_id;
	if (r->map_n != 0 && !map_byte(r, &g)) {
		r->st.drop_map++;
		return;
	}

	if (now < r->next_out_ms) {
		/* Last is best: keep only the newest frame. */
		if (r->pending)
			r->st.replaced++;
		r->st.held++;
		r->held = g;
		r->held_to = to;
		r->pending = true;
		return;
	}
	/* A held frame not yet released is older than this one. */
	if (r->pending) {
		r->st.replaced++;
		r->pending = false;
	}
	send_all(r, &g, to, now, cb, arg);
}

/*
 * Routes a frame received on bus at time now, calling cb for each frame
 * to send now. For each destination bus, the first route in the table
 * that matches and sends to that bus takes the frame, so one frame can
 * feed several routes that send to different buses.
 *
 * Returns the number of routes that took the frame; 0 means no route
 * matched.
 */
unsigned
route_input(struct gw_route *routes, unsigned n, enum gw_bus bus,
    const struct gw_frame *f, uint64_t now, route_send_cb_t *cb, void *arg)
{
	uint8_t claimed = 0, to;
	unsigned i, hits = 0;

	for (i = 0; i < n; i++) {
		if (!route_match(&routes[i], bus, f))
			continue;
		to = routes[i].to & ~claimed;
		if (to == 0)
			continue;
		claimed |= to;
		hits++;
		route_frame(&routes[i], f, to, now, cb, arg);
	}
	return (hits);
}

/*
 * Runs the timers at time now: sends held frames whose interval has
 * passed, and the timeout frame of each route that has had no input for
 * its timeout. Called from the gateway core's tick.
 */
void
route_tick(struct gw_route *routes, unsigned n, uint64_t now,
    route_send_cb_t *cb, void *arg)
{
	struct gw_route *r;
	unsigned i;

	for (i = 0; i < n; i++) {
		r = &routes[i];
		if (r->pending && now >= r->next_out_ms) {
			r->pending = false;
			send_all(r, &r->held, r->held_to, now, cb, arg);
		}
		if (r->timeout_ms != 0 && !r->timed_out &&
		    now >= r->last_in_ms + r->timeout_ms) {
			r->timed_out = true;
			r->st.timeouts++;
			send_all(r, &r->timeout_frame, r->to, now, cb, arg);
		}
	}
}

/*
 * Returns the earliest time at which route_tick() has work to do, or
 * UINT64_MAX if no timer is running.
 */
uint64_t
route_next_deadline(const struct gw_route *routes, unsigned n)
{
	const struct gw_route *r;
	uint64_t t, next = UINT64_MAX;
	unsigned i;

	for (i = 0; i < n; i++) {
		r = &routes[i];
		if (r->pending && r->next_out_ms < next)
			next = r->next_out_ms;
		if (r->timeout_ms != 0 && !r->timed_out) {
			t = r->last_in_ms + r->timeout_ms;
			if (t < next)
				next = t;
		}
	}
	return (next);
}
