/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The app channel's messages. See gw_app.h.
 *
 * Every function here runs with the caller's lock held over the ring.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "acf.h"
#include "gw_app.h"
#include "gw_app_msg.h"
#include "gw_frame.h"
#include "ring.h"

/* The most frames one reply carries, and the most pairs one request. */
#define REPLY_MAX (sizeof(((zw_gw_wait_reply_t *)0)->f) / sizeof(zw_frame_t))
#define SUB_MAX	  (sizeof(((zw_gw_wait_t *)0)->sub) / sizeof(zw_sub_t))

/* The bus bits a reply carries, as in GW_STATUS byte 0. */
#define BUS_UP_MASK 0x03

/*
 * Checks a ZW_GW_WAIT request of len bytes: 1 to 16 pairs, each on the
 * CAN or the 10BASE-T1S bus with an 11-bit identifier, all of them in
 * the bytes received. Returns 0 or EINVAL.
 */
int
gw_app_wait_check(const zw_gw_wait_t *req, size_t len)
{
	unsigned i;

	if (len < offsetof(zw_gw_wait_t, sub))
		return (EINVAL);
	if (req->count == 0 || req->count > SUB_MAX)
		return (EINVAL);
	if (len < offsetof(zw_gw_wait_t, sub) + req->count * sizeof(zw_sub_t))
		return (EINVAL);
	for (i = 0; i < req->count; i++) {
		if (req->sub[i].bus != ZW_BUS_CAN &&
		    req->sub[i].bus != ZW_BUS_T1S)
			return (EINVAL);
		if (req->sub[i].id > GW_SFF_MASK)
			return (EINVAL);
	}
	return (0);
}

/*
 * Returns the sequence number after which a new request wants frames:
 * its own, or the ring's newest for 0 ("from now on").
 */
uint32_t
gw_app_wait_after(const struct ring *r, const zw_gw_wait_t *req)
{
	return (req->after_seq != 0 ? req->after_seq : r->last);
}

/* Whether a frame with this bus, identifier and flags is one req wants. */
static bool
wanted(const zw_gw_wait_t *req, uint8_t bus, uint32_t id, uint8_t flags)
{
	unsigned i;

	if ((flags & GW_F_EFF) != 0)
		return (false);
	for (i = 0; i < req->count; i++)
		if (req->sub[i].bus == bus && req->sub[i].id == id)
			return (true);
	return (false);
}

/*
 * Counts the frames req wants among those that were overwritten after
 * sequence number after and before the ring's oldest whole frame. Frames
 * whose identifier is no longer kept either are all counted. Returns the
 * sequence number from which the ring still holds whole frames.
 */
static uint32_t
count_lost(const struct ring *r, const zw_gw_wait_t *req, uint32_t after,
    uint32_t *lost)
{
	const struct ring_id *id;
	uint32_t oldest, seq;

	*lost = 0;
	oldest = ring_oldest(r);
	if (after >= oldest)
		return (after + 1);
	for (seq = after + 1; seq < oldest; seq++) {
		id = ring_get_id(r, seq);
		if (id == NULL) {
			/* Nothing kept of seq: count it and those after it. */
			if (r->last > RING_IDS && seq <= r->last - RING_IDS) {
				*lost += r->last - RING_IDS + 1 - seq;
				seq = r->last - RING_IDS;
			} else
				(*lost)++;
			continue;
		}
		if (wanted(req, id->bus, id->id, id->flags))
			(*lost)++;
	}
	return (oldest);
}

/*
 * Decides whether the request req, which has seen frames up to sequence
 * number *after, has news, with bus_up the bus bits of now. If it has,
 * fills rep and returns true. If not, moves *after to the ring's newest
 * frame, since none up to there is one req wants, and returns false.
 *
 * rep->last_seq is the sequence number to give in the next request: the
 * ring's newest, or the last frame in rep if more frames are waiting
 * than one reply carries.
 */
bool
gw_app_wait_reply(const struct ring *r, uint8_t bus_up, const zw_gw_wait_t *req,
    uint32_t *after, zw_gw_wait_reply_t *rep)
{
	const struct ring_entry *e;
	uint32_t lost, seq;

	memset(rep, 0, sizeof(*rep));
	bus_up &= BUS_UP_MASK;
	rep->bus_up = bus_up;
	rep->last_seq = r->last;

	/* A number the ring has not given out: the gateway started again. */
	if (*after > r->last)
		return (true);

	seq = count_lost(r, req, *after, &lost);
	rep->dropped = lost > UINT16_MAX ? UINT16_MAX : (uint16_t)lost;
	/* seq becomes 0 only by going past UINT32_MAX. */
	for (; seq != 0 && seq <= r->last; seq++) {
		e = ring_get(r, seq);
		if (e == NULL || !wanted(req, e->bus, e->f.id, e->f.flags))
			continue;
		if (rep->count == REPLY_MAX) {
			/* More to come: the next request goes on from here. */
			rep->last_seq = seq - 1;
			break;
		}
		gw_app_frame_pack(&rep->f[rep->count++], (enum gw_bus)e->bus,
		    &e->f);
	}
	if (rep->count != 0 || rep->dropped != 0 ||
	    (req->bus_up & BUS_UP_MASK) != bus_up)
		return (true);
	*after = r->last;
	return (false);
}

/*
 * Checks a ZW_GW_SEND message of len bytes and turns its frame into the
 * gateway's frame and bus. A frame with fd 0 is a classic frame of up to
 * 8 bytes; with fd 1 it is a CAN FD frame of a CAN FD length, sent with
 * bit rate switching on CAN. Returns 0 or EINVAL.
 */
int
gw_app_send_check(const zw_gw_send_t *msg, size_t len, enum gw_bus *bus,
    struct gw_frame *f)
{
	const zw_frame_t *zf = &msg->f;

	if (len < offsetof(zw_gw_send_t, f.data))
		return (EINVAL);
	if (zf->bus != ZW_BUS_CAN && zf->bus != ZW_BUS_T1S)
		return (EINVAL);
	if (zf->id > GW_SFF_MASK || zf->fd > 1 || zf->len > GW_MAX_DATA)
		return (EINVAL);
	if (zf->fd == 0 && zf->len > GW_MAX_DATA_CLASSIC)
		return (EINVAL);
	if (zf->fd == 1 && !acf_fd_len_ok(zf->len))
		return (EINVAL);
	if (len < offsetof(zw_gw_send_t, f.data) + zf->len)
		return (EINVAL);

	memset(f, 0, sizeof(*f));
	*bus = zf->bus == ZW_BUS_CAN ? GW_BUS_CAN : GW_BUS_T1S;
	f->id = zf->id;
	f->len = zf->len;
	if (zf->fd == 1) {
		f->flags |= GW_F_FD;
		if (*bus == GW_BUS_CAN)
			f->flags |= GW_F_BRS;
	}
	memcpy(f->data, zf->data, zf->len);
	return (0);
}

/* Fills zf with a frame that bus delivered. Unused bytes are zero. */
void
gw_app_frame_pack(zw_frame_t *zf, enum gw_bus bus, const struct gw_frame *f)
{
	uint8_t len = f->len > GW_MAX_DATA ? GW_MAX_DATA : f->len;

	memset(zf, 0, sizeof(*zf));
	zf->id = f->id;
	zf->bus = bus == GW_BUS_CAN ? ZW_BUS_CAN : ZW_BUS_T1S;
	zf->len = len;
	zf->fd = (f->flags & GW_F_FD) != 0 ? 1 : 0;
	memcpy(zf->data, f->data, len);
}

/*
 * Holds a request until there is news. Returns its slot, or NULL if
 * GW_APP_WAITERS requests are held already.
 */
struct gw_app_waiter *
gw_app_park(struct gw_app_waiters *ws, int64_t rcvid, int32_t scoid,
    const zw_gw_wait_t *req, uint32_t after)
{
	struct gw_app_waiter *w;
	unsigned i;

	for (i = 0; i < GW_APP_WAITERS; i++) {
		w = &ws->w[i];
		if (w->rcvid != 0)
			continue;
		w->rcvid = rcvid;
		w->scoid = scoid;
		w->after = after;
		w->req = *req;
		ws->n++;
		return (w);
	}
	return (NULL);
}

/* Frees the slot of a request that has had its reply. */
void
gw_app_unpark(struct gw_app_waiters *ws, struct gw_app_waiter *w)
{
	if (w->rcvid == 0)
		return;
	w->rcvid = 0;
	ws->n--;
}

/* Returns the held request with receive ID rcvid, or NULL. */
struct gw_app_waiter *
gw_app_find(struct gw_app_waiters *ws, int64_t rcvid)
{
	unsigned i;

	if (rcvid == 0)
		return (NULL);
	for (i = 0; i < GW_APP_WAITERS; i++)
		if (ws->w[i].rcvid == rcvid)
			return (&ws->w[i]);
	return (NULL);
}

/*
 * Forgets every request held for the client connection scoid, which has
 * gone. Returns how many there were.
 */
unsigned
gw_app_drop_client(struct gw_app_waiters *ws, int32_t scoid)
{
	unsigned i, n = 0;

	for (i = 0; i < GW_APP_WAITERS; i++) {
		if (ws->w[i].rcvid != 0 && ws->w[i].scoid == scoid) {
			gw_app_unpark(ws, &ws->w[i]);
			n++;
		}
	}
	return (n);
}
