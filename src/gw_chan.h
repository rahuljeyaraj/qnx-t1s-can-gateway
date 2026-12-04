/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The app channel: a QNX message-passing channel, attached by name with
 * name_attach(), through which local processes read frames from the
 * buses and send frames to them (gw_app_msg.h).
 *
 * The thread that calls gw_chan_run() receives on the channel. It shares
 * the gateway core, the ports and the frame ring with the event loop,
 * under one mutex that both threads hold while they use them. The event
 * loop calls gw_chan_poke() after each pass, and the channel answers the
 * requests it holds that now have news. The channel keeps no state for a
 * client besides the requests it holds.
 *
 * The channel is created without _NTO_CHF_FIXED_PRIORITY, so the
 * receiving thread runs at the priority of the client it serves.
 *
 * QNX only.
 */

#ifndef GW_CHAN_H
#define GW_CHAN_H

#include <sys/dispatch.h>

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "conf.h"
#include "gw.h"
#include "gw_app.h"
#include "ring.h"

struct gw_chan_stats {
	uint32_t waits;	    /* ZW_GW_WAIT requests */
	uint32_t held;	    /* of those, held until there was news */
	uint32_t replies;   /* ZW_GW_WAIT replies */
	uint32_t sends;	    /* ZW_GW_SEND requests */
	uint32_t sent;	    /* of those, frames sent */
	uint32_t rejected;  /* requests answered with an error */
	uint32_t unblocked; /* held requests whose client gave up waiting */
	uint32_t gone;	    /* held requests whose client went away */
};

struct gw_chan {
	name_attach_t *att;
	int coid; /* to our own channel, for pulses; -1 when closed */
	char name[CONF_NAME_MAX];
	pthread_mutex_t *lock;
	struct gw *gw;
	const struct ring *ring;
	/* Under the lock. */
	struct gw_app_waiters ws;
	uint32_t told_seq; /* the ring's newest at the last poke */
	uint8_t told_up;   /* the bus bits at the last poke */
	bool posted;	   /* a news pulse is on its way */
	int pulse_err;	   /* last pulse error logged, 0 after a pulse */
	struct gw_chan_stats st;
};

int gw_chan_open(struct gw_chan *ch, const char *name, pthread_mutex_t *lock,
    struct gw *gw, const struct ring *ring);
int gw_chan_run(struct gw_chan *ch);
void gw_chan_poke(struct gw_chan *ch);
void gw_chan_stop(struct gw_chan *ch);
void gw_chan_close(struct gw_chan *ch);
void gw_chan_dump(const struct gw_chan *ch);

#endif /* GW_CHAN_H */
