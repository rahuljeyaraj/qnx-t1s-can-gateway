/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The routing table: one-way routes from one bus to one or more others,
 * each matching CAN identifiers by value and mask.
 *
 * A route can rewrite the identifier, set or clear the CAN FD format for
 * frames it sends on CAN, map the value of one payload byte, keep a
 * minimum interval between the frames it sends (the newest frame waiting
 * replaces an older one: "last is best"), and send a fixed frame once
 * when its source goes quiet.
 *
 * The table does no I/O. route_input() and route_tick() hand each frame
 * to send to a callback; the gateway core does the sending and counts the
 * result in the route's statistics.
 *
 * Portable C99: standard headers only.
 */

#ifndef ROUTE_H
#define ROUTE_H

#include <stdbool.h>
#include <stdint.h>

#include "gw_frame.h"

#define ROUTE_NAME_MAX 24 /* bytes, with the terminating NUL */
#define ROUTE_MAP_MAX  8  /* byte map entries */

/* A destination set: bit (1 << bus) for each enum gw_bus. */
#define ROUTE_TO(bus) (1U << (bus))

/* out_fd and out_brs: leave the frame's own setting. */
#define ROUTE_KEEP (-1)

struct gw_route_stats {
	uint32_t in;	    /* frames matched */
	uint32_t out;	    /* frames sent, per destination */
	uint32_t held;	    /* frames held back by min_interval_ms */
	uint32_t replaced;  /* held frames replaced by a newer one */
	uint32_t drop_down; /* not sent: destination bus down */
	uint32_t drop_len;  /* not sent: does not fit the CAN format */
	uint32_t drop_map;  /* not sent: byte missing or not in the map */
	uint32_t drop_send; /* not sent: the port returned an error */
	uint32_t timeouts;  /* timeout frames sent (once per quiet spell) */
};

struct gw_route {
	char name[ROUTE_NAME_MAX];

	/* Match: frames from bus "from" with (id & mask) == match_id. */
	enum gw_bus from; /* GW_BUS_CAN or GW_BUS_T1S */
	uint32_t match_id;
	uint32_t mask;
	bool eff; /* match 29-bit identifiers, else 11-bit */

	uint8_t to; /* ROUTE_TO() bits; never empty */

	/* Changes to the frame. */
	int64_t out_id; /* new identifier, or ROUTE_KEEP */
	int out_fd;	/* on CAN only: 0 classic, 1 CAN FD, or ROUTE_KEEP */
	int out_brs;	/* on CAN, CAN FD frames only: 0, 1 or ROUTE_KEEP */
	uint8_t map_n;	/* byte map entries; 0 = no map */
	uint8_t map_byte;
	uint8_t map_from[ROUTE_MAP_MAX];
	uint8_t map_to[ROUTE_MAP_MAX];

	uint32_t min_interval_ms; /* 0 = none */
	uint32_t timeout_ms;	  /* 0 = none */
	/* Sent to every destination after timeout_ms without input. */
	struct gw_frame timeout_frame;

	/* State, kept by the routing functions. */
	uint64_t last_in_ms;  /* time of the last matching frame */
	uint64_t next_out_ms; /* no frame goes out before this time */
	bool pending;	      /* "held" waits for next_out_ms */
	bool timed_out;	      /* the timeout frame went out */
	uint8_t held_to;      /* destinations of "held" */
	struct gw_frame held;

	struct gw_route_stats st;
};

/*
 * Called once per frame to send. The frame is valid only during the call.
 * The callback must not call the routing functions.
 */
typedef void route_send_cb_t(void *arg, struct gw_route *r, enum gw_bus bus,
    const struct gw_frame *f);

void route_reset(struct gw_route *routes, unsigned n, uint64_t now);
bool route_match(const struct gw_route *r, enum gw_bus bus,
    const struct gw_frame *f);
unsigned route_input(struct gw_route *routes, unsigned n, enum gw_bus bus,
    const struct gw_frame *f, uint64_t now, route_send_cb_t *cb, void *arg);
void route_tick(struct gw_route *routes, unsigned n, uint64_t now,
    route_send_cb_t *cb, void *arg);
uint64_t route_next_deadline(const struct gw_route *routes, unsigned n);

#endif /* ROUTE_H */
