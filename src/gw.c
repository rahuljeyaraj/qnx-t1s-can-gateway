/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The gateway core. See gw.h.
 *
 * A bus that is down gets nothing: frames for it are counted and
 * dropped, not queued, so that a bus coming back never receives stale
 * values. A failed send is counted and logged, never retried. The ports
 * own the bus states and report each change with gw_bus_state().
 *
 * Portable C99: standard headers only.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "conf.h"
#include "gw.h"
#include "gw_frame.h"
#include "route.h"

#define MSG_MAX 512

static const char *const state_names[GW_STATE_N] = {
	[GW_STATE_DOWN] = "down",
	[GW_STATE_UP] = "up",
	[GW_STATE_PASSIVE] = "error passive",
};

/* Returns the name of a bus state, such as "up". */
const char *
gw_state_name(enum gw_state state)
{
	if ((unsigned)state >= GW_STATE_N)
		return ("?");
	return (state_names[state]);
}

static void
gw_log(const struct gw *gw, enum gw_log level, const char *fmt, ...)
{
	char msg[MSG_MAX];
	va_list ap;

	if (level > gw->conf->log_level)
		return;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	gw->env->log(gw->env->arg, level, msg);
}

/*
 * Sends f on bus if the bus is up. Counts the result for the bus, and for
 * route r if the frame came from one. Returns true if it was sent.
 */
static bool
send_frame(struct gw *gw, struct gw_route *r, enum gw_bus bus,
    const struct gw_frame *f)
{
	struct gw_bus_stats *st = &gw->st[bus];
	int error;

	if (gw->state[bus] == GW_STATE_DOWN) {
		st->drop_down++;
		if (r != NULL)
			r->st.drop_down++;
		return (false);
	}
	error = gw->env->send(gw->env->arg, bus, f);
	if (error != 0) {
		st->drop_send++;
		if (r != NULL)
			r->st.drop_send++;
		/* Log a run of the same error once. */
		if (error != gw->send_err[bus])
			gw_log(gw, GW_LOG_WARN, "%s: send failed: %s",
			    conf_bus_name(bus), strerror(error));
		gw->send_err[bus] = error;
		return (false);
	}
	gw->send_err[bus] = 0;
	st->tx++;
	if (r != NULL)
		r->st.out++;
	return (true);
}

/* The routing table's send callback. */
static void
route_send(void *arg, struct gw_route *r, enum gw_bus bus,
    const struct gw_frame *f)
{
	send_frame(arg, r, bus, f);
}

/*
 * Starts the core with the configuration conf, which it uses (and whose
 * route state it changes) from now on. Every bus starts down; the ports
 * report when each comes up. Called once at start-up.
 */
void
gw_init(struct gw *gw, struct gw_conf *conf, const struct gw_env *env)
{
	uint64_t now;
	int bus;

	memset(gw, 0, sizeof(*gw));
	gw->conf = conf;
	gw->env = env;
	for (bus = 0; bus < GW_BUS_N; bus++)
		gw->state[bus] = GW_STATE_DOWN;
	now = env->now_ms(env->arg);
	route_reset(conf->routes, conf->nroutes, now);
	gw->next_status_ms = now;
}

/*
 * Routes one frame received on bus. from_self marks a frame that the
 * gateway sent itself, which the 10BASE-T1S port sees again on a shared
 * medium: it is counted and ignored, so no frame crosses the gateway
 * twice. Called from the event loop for each frame a port reads.
 */
void
gw_input(struct gw *gw, enum gw_bus bus, const struct gw_frame *f,
    bool from_self)
{
	struct gw_conf *c = gw->conf;
	struct gw_bus_stats *st;
	uint64_t now;

	if ((unsigned)bus >= GW_BUS_N)
		return;
	st = &gw->st[bus];
	st->rx++;
	if (from_self) {
		st->self++;
		return;
	}
	now = gw->env->now_ms(gw->env->arg);
	if (route_input(c->routes, c->nroutes, bus, f, now, route_send, gw) ==
	    0) {
		st->unrouted++;
		gw_log(gw, GW_LOG_DEBUG, "%s: no route for id 0x%lx",
		    conf_bus_name(bus), (unsigned long)f->id);
	}
}

/*
 * Records the state a port reports for its bus, and logs each change.
 * Frames for a bus that is down are dropped from now on; nothing held
 * back is sent when it comes up again. Called from the event loop.
 */
void
gw_bus_state(struct gw *gw, enum gw_bus bus, enum gw_state state)
{
	if ((unsigned)bus >= GW_BUS_N || (unsigned)state >= GW_STATE_N ||
	    gw->state[bus] == state)
		return;
	gw_log(gw, GW_LOG_INFO, "%s: %s -> %s", conf_bus_name(bus),
	    gw_state_name(gw->state[bus]), gw_state_name(state));
	gw->state[bus] = state;
	gw->send_err[bus] = 0;
}

/*
 * Returns which buses are up, as GW_STATUS byte 0 says it: the
 * GW_STATUS_CAN_UP and GW_STATUS_T1S_UP bits. A CAN bus in the error
 * passive state counts as up.
 */
uint8_t
gw_bus_up(const struct gw *gw)
{
	uint8_t up = 0;

	if (gw->state[GW_BUS_CAN] != GW_STATE_DOWN)
		up |= GW_STATUS_CAN_UP;
	if (gw->state[GW_BUS_T1S] != GW_STATE_DOWN)
		up |= GW_STATUS_T1S_UP;
	return (up);
}

/*
 * Sends one frame that a local process gave, on bus, without the routing
 * table. It is counted on the bus like a routed frame. Returns 0,
 * ENETDOWN if the bus is down, or the error of the port's send.
 */
int
gw_send(struct gw *gw, enum gw_bus bus, const struct gw_frame *f)
{
	if ((unsigned)bus >= GW_BUS_N)
		return (EINVAL);
	if (gw->state[bus] == GW_STATE_DOWN) {
		gw->st[bus].drop_down++;
		return (ENETDOWN);
	}
	if (!send_frame(gw, NULL, bus, f))
		return (gw->send_err[bus] != 0 ? gw->send_err[bus] : EIO);
	return (0);
}

/* Sends GW_STATUS to every bus that is up. */
static void
send_status(struct gw *gw)
{
	struct gw_frame f;
	int bus;

	memset(&f, 0, sizeof(f));
	f.id = GW_STATUS_ID;
	f.len = GW_STATUS_LEN;
	f.data[0] = gw_bus_up(gw);
	f.data[1] = gw->status_count++;
	for (bus = 0; bus < GW_BUS_N; bus++)
		if (gw->state[bus] != GW_STATE_DOWN)
			send_frame(gw, NULL, (enum gw_bus)bus, &f);
}

/*
 * Runs the timers that are due: held frames, route timeouts and the
 * status frame. Called from the event loop whenever it wakes, at the
 * latest at gw_next_deadline_ms().
 */
void
gw_tick(struct gw *gw)
{
	struct gw_conf *c = gw->conf;
	uint64_t now;

	now = gw->env->now_ms(gw->env->arg);
	route_tick(c->routes, c->nroutes, now, route_send, gw);
	if (c->status_interval_ms != 0 && now >= gw->next_status_ms) {
		send_status(gw);
		gw->next_status_ms += c->status_interval_ms;
		/* After a late wake-up, go on from now rather than catch up. */
		if (gw->next_status_ms <= now)
			gw->next_status_ms = now + c->status_interval_ms;
	}
}

/*
 * Returns the time at which gw_tick() next has work to do, in the
 * clock's milliseconds, or UINT64_MAX if no timer is running. The event
 * loop sleeps until then or until a frame arrives.
 */
uint64_t
gw_next_deadline_ms(const struct gw *gw)
{
	const struct gw_conf *c = gw->conf;
	uint64_t next;

	next = route_next_deadline(c->routes, c->nroutes);
	if (c->status_interval_ms != 0 && gw->next_status_ms < next)
		next = gw->next_status_ms;
	return (next);
}

/*
 * Logs every counter at the info level: one line per bus, one per route.
 * Called at exit and on request.
 */
void
gw_dump(const struct gw *gw)
{
	const struct gw_bus_stats *b;
	const struct gw_route_stats *s;
	const struct gw_route *r;
	unsigned i;
	int bus;

	for (bus = 0; bus < GW_BUS_N; bus++) {
		b = &gw->st[bus];
		gw_log(gw, GW_LOG_INFO,
		    "bus %s: %s, rx %lu, self %lu, unrouted %lu, tx %lu, "
		    "drop_down %lu, drop_send %lu",
		    conf_bus_name((enum gw_bus)bus),
		    gw_state_name(gw->state[bus]), (unsigned long)b->rx,
		    (unsigned long)b->self, (unsigned long)b->unrouted,
		    (unsigned long)b->tx, (unsigned long)b->drop_down,
		    (unsigned long)b->drop_send);
	}
	for (i = 0; i < gw->conf->nroutes; i++) {
		r = &gw->conf->routes[i];
		s = &r->st;
		gw_log(gw, GW_LOG_INFO,
		    "route %s: in %lu, out %lu, held %lu, replaced %lu, "
		    "drop_down %lu, drop_len %lu, drop_map %lu, drop_send %lu, "
		    "timeouts %lu",
		    r->name, (unsigned long)s->in, (unsigned long)s->out,
		    (unsigned long)s->held, (unsigned long)s->replaced,
		    (unsigned long)s->drop_down, (unsigned long)s->drop_len,
		    (unsigned long)s->drop_map, (unsigned long)s->drop_send,
		    (unsigned long)s->timeouts);
	}
}
