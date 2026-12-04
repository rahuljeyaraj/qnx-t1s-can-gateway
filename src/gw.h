/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The gateway core: takes the frames the ports receive, routes them by
 * the configuration, and sends the results through the platform's send
 * function. It keeps a state per bus, drops frames for a bus that is
 * down (nothing is queued for later), sends the gateway status frame,
 * and runs the routing table's timers.
 *
 * The core does no I/O of its own: struct gw_env gives it a send
 * function, a clock and a log. The QNX process provides them in the
 * gateway, and the test bench on the host. The core has no lock: its
 * caller makes sure that one call at a time runs.
 *
 * Portable C99: standard headers only.
 */

#ifndef GW_H
#define GW_H

#include <stdbool.h>
#include <stdint.h>

#include "conf.h"
#include "gw_frame.h"
#include "route.h"

/*
 * GW_STATUS, sent every status_interval_ms to each bus that is up: an
 * 11-bit classic frame from this project's demo catalogue (not a
 * standard). Byte 0 holds the bus bits below, byte 1 a counter that goes
 * up by one with each period and wraps.
 */
#define GW_STATUS_ID	 0x7f0
#define GW_STATUS_LEN	 2
#define GW_STATUS_CAN_UP 0x01
#define GW_STATUS_T1S_UP 0x02

/* Bus states, as the ports report them. */
enum gw_state {
	GW_STATE_DOWN,	  /* no frames can be sent */
	GW_STATE_UP,	  /* working */
	GW_STATE_PASSIVE, /* CAN error passive: still sending */
	GW_STATE_N
};

/* What the core needs from the platform. */
struct gw_env {
	/*
	 * Sends one frame on a bus that the core believes is up. Returns 0,
	 * or an errno value; the core counts the error and never retries.
	 * Must not call back into the core.
	 */
	int (*send)(void *arg, enum gw_bus bus, const struct gw_frame *f);
	/* A monotonic clock, in milliseconds. */
	uint64_t (*now_ms)(void *arg);
	/* Writes one log message; the core has already filtered by level. */
	void (*log)(void *arg, enum gw_log level, const char *msg);
	void *arg;
};

struct gw_bus_stats {
	uint32_t rx;	    /* frames received */
	uint32_t self;	    /* of those, our own frames, ignored */
	uint32_t unrouted;  /* of those, frames no route matched */
	uint32_t tx;	    /* frames sent */
	uint32_t drop_down; /* frames not sent: the bus was down */
	uint32_t drop_send; /* frames not sent: send returned an error */
};

struct gw {
	struct gw_conf *conf;
	const struct gw_env *env;
	enum gw_state state[GW_BUS_N];
	struct gw_bus_stats st[GW_BUS_N];
	int send_err[GW_BUS_N];	 /* last send error logged, 0 after a send */
	uint64_t next_status_ms; /* when GW_STATUS goes out next */
	uint8_t status_count;	 /* GW_STATUS byte 1 */
};

void gw_init(struct gw *gw, struct gw_conf *conf, const struct gw_env *env);
void gw_input(struct gw *gw, enum gw_bus bus, const struct gw_frame *f,
    bool from_self);
void gw_bus_state(struct gw *gw, enum gw_bus bus, enum gw_state state);
void gw_tick(struct gw *gw);
uint8_t gw_bus_up(const struct gw *gw);
int gw_send(struct gw *gw, enum gw_bus bus, const struct gw_frame *f);
uint64_t gw_next_deadline_ms(const struct gw *gw);
void gw_dump(const struct gw *gw);
const char *gw_state_name(enum gw_state state);

#endif /* GW_H */
