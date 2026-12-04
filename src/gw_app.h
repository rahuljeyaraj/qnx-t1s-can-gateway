/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The app channel's messages, without the message passing: checking a
 * request, deciding whether a waiting request has news, filling its
 * reply from the frame ring, turning a frame an app sends into a gateway
 * frame, and the table of requests held until there is news.
 * gw_app_msg.h defines the messages; gw_chan.c receives and replies.
 *
 * ZW_GW_WAIT names up to 16 (bus, identifier) pairs. The reply carries
 * up to 8 frames that match one of them, newer than the sequence number
 * the request gives, together with the bus bits of GW_STATUS byte 0. A
 * request is news, and answered at once, if the ring holds a matching
 * frame it has not seen, if a matching frame was lost from the ring, if
 * the bus bits differ from the ones it gives, or if its sequence number
 * is newer than any the ring has given out (the gateway started again).
 *
 * C11. Besides standard headers it needs only _IO_MAX from QNX's
 * <sys/iomsg.h>, through gw_app_msg.h; the host tests build it with a
 * stand-in for that header (tests/qnx/sys/iomsg.h).
 */

#ifndef GW_APP_H
#define GW_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gw_app_msg.h"
#include "gw_frame.h"
#include "ring.h"

/* Requests held at once, across all clients. */
#define GW_APP_WAITERS 32

/* A ZW_GW_WAIT request held until there is news. rcvid 0 = free. */
struct gw_app_waiter {
	int64_t rcvid;
	int32_t scoid;	/* the client's connection, for its disconnect */
	uint32_t after; /* frames up to this sequence number are seen */
	zw_gw_wait_t req;
};

struct gw_app_waiters {
	unsigned n; /* slots in use */
	struct gw_app_waiter w[GW_APP_WAITERS];
};

int gw_app_wait_check(const zw_gw_wait_t *req, size_t len);
uint32_t gw_app_wait_after(const struct ring *r, const zw_gw_wait_t *req);
bool gw_app_wait_reply(const struct ring *r, uint8_t bus_up,
    const zw_gw_wait_t *req, uint32_t *after, zw_gw_wait_reply_t *rep);
int gw_app_send_check(const zw_gw_send_t *msg, size_t len, enum gw_bus *bus,
    struct gw_frame *f);
void gw_app_frame_pack(zw_frame_t *zf, enum gw_bus bus,
    const struct gw_frame *f);

struct gw_app_waiter *gw_app_park(struct gw_app_waiters *ws, int64_t rcvid,
    int32_t scoid, const zw_gw_wait_t *req, uint32_t after);
void gw_app_unpark(struct gw_app_waiters *ws, struct gw_app_waiter *w);
struct gw_app_waiter *gw_app_find(struct gw_app_waiters *ws, int64_t rcvid);
unsigned gw_app_drop_client(struct gw_app_waiters *ws, int32_t scoid);

#endif /* GW_APP_H */
