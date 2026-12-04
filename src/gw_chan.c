/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The app channel. See gw_chan.h for the threads and gw_app.h for what
 * the messages mean.
 *
 * Messages and pulses on the channel:
 *
 *	_IO_CONNECT		from name_open(): EOK
 *	other _IO_* types	ENOSYS
 *	ZW_GW_WAIT		the reply now if there is news, else held
 *	ZW_GW_SEND		EOK, ENETDOWN or EINVAL
 *	_PULSE_CODE_UNBLOCK	a held request's client wants to stop
 *				waiting: EINTR to it, and it is forgotten
 *	_PULSE_CODE_DISCONNECT	a client has gone: its held requests are
 *				forgotten and its connection detached
 *	PULSE_NEWS		from the event loop: answer the held
 *				requests that have news
 *	PULSE_STOP		from the event loop: stop receiving
 *
 * QNX only.
 */

#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/netmgr.h>
#include <sys/neutrino.h>

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "conf.h"
#include "gw.h"
#include "gw_app.h"
#include "gw_app_msg.h"
#include "gw_chan.h"
#include "gw_frame.h"
#include "gw_qnx.h"
#include "ring.h"

/* Pulses the event loop sends to the channel. */
#define PULSE_NEWS (_PULSE_CODE_MINAVAIL + 0)
#define PULSE_STOP (_PULSE_CODE_MINAVAIL + 1)

/* Everything that arrives on the channel. */
union chan_msg {
	uint16_t type;
	struct _pulse pulse;
	zw_gw_wait_t wait;
	zw_gw_send_t send;
};

/*
 * Attaches the name and connects to the channel, for the pulses of
 * gw_chan_poke() and gw_chan_stop(). lock guards gw and ring, which the
 * channel uses. Returns 0 or an errno value, for example EEXIST if
 * another process has the name.
 */
int
gw_chan_open(struct gw_chan *ch, const char *name, pthread_mutex_t *lock,
    struct gw *gw, const struct ring *ring)
{
	int error;

	memset(ch, 0, sizeof(*ch));
	ch->coid = -1;
	strncpy(ch->name, name, sizeof(ch->name) - 1);
	ch->lock = lock;
	ch->gw = gw;
	ch->ring = ring;

	/* No dispatch handle: a channel without _NTO_CHF_FIXED_PRIORITY. */
	ch->att = name_attach(NULL, name, 0);
	if (ch->att == NULL)
		return (errno);
	ch->coid = ConnectAttach(ND_LOCAL_NODE, 0, ch->att->chid,
	    _NTO_SIDE_CHANNEL, 0);
	if (ch->coid == -1) {
		error = errno;
		name_detach(ch->att, 0);
		ch->att = NULL;
		return (error);
	}
	return (0);
}

/* Detaches the name. Called after gw_chan_run() has returned. */
void
gw_chan_close(struct gw_chan *ch)
{
	if (ch->coid != -1)
		ConnectDetach(ch->coid);
	ch->coid = -1;
	if (ch->att != NULL)
		name_detach(ch->att, 0);
	ch->att = NULL;
}

/*
 * Sends a pulse to the channel at the caller's priority. Returns 0 or an
 * errno value.
 */
static int
pulse(struct gw_chan *ch, int code)
{
	if (MsgSendPulse(ch->coid, -1, code, 0) == -1)
		return (errno);
	return (0);
}

/*
 * Tells the channel thread to look at its held requests if the ring has
 * new frames or the bus bits changed since the last call. Called by the
 * event loop, with the lock held, at the end of each pass.
 */
void
gw_chan_poke(struct gw_chan *ch)
{
	uint8_t up = gw_bus_up(ch->gw);
	int error;

	if (ch->ring->last == ch->told_seq && up == ch->told_up)
		return;
	ch->told_seq = ch->ring->last;
	ch->told_up = up;
	/* A request that arrives later looks at the ring itself. */
	if (ch->ws.n == 0 || ch->posted)
		return;
	error = pulse(ch, PULSE_NEWS);
	if (error == 0) {
		ch->posted = true;
		ch->pulse_err = 0;
	} else if (error != ch->pulse_err) {
		gw_qnx_logf(GW_LOG_WARN, "app channel %s: pulse: %s", ch->name,
		    strerror(error));
		ch->pulse_err = error;
	}
}

/* Makes gw_chan_run() return. Called by the event loop as it stops. */
void
gw_chan_stop(struct gw_chan *ch)
{
	int error;

	error = pulse(ch, PULSE_STOP);
	if (error != 0)
		gw_qnx_logf(GW_LOG_ERROR, "app channel %s: stop pulse: %s",
		    ch->name, strerror(error));
}

/* Answers each held request that has news. Lock held. */
static void
answer_held(struct gw_chan *ch)
{
	zw_gw_wait_reply_t rep;
	struct gw_app_waiter *w;
	uint8_t up = gw_bus_up(ch->gw);
	unsigned i;

	for (i = 0; i < GW_APP_WAITERS && ch->ws.n != 0; i++) {
		w = &ch->ws.w[i];
		if (w->rcvid == 0 ||
		    !gw_app_wait_reply(ch->ring, up, &w->req, &w->after, &rep))
			continue;
		/* A client that has gone makes this fail; nothing to do. */
		(void)MsgReply(w->rcvid, EOK, &rep, sizeof(rep));
		ch->st.replies++;
		gw_app_unpark(&ch->ws, w);
	}
}

/* Lock held. */
static void
on_pulse(struct gw_chan *ch, const struct _pulse *p)
{
	struct gw_app_waiter *w;

	switch (p->code) {
	case _PULSE_CODE_UNBLOCK:
		/* A request that already had its reply is not found. */
		w = gw_app_find(&ch->ws, (int64_t)p->value.sival_long);
		if (w == NULL)
			break;
		(void)MsgError(w->rcvid, EINTR);
		ch->st.unblocked++;
		gw_app_unpark(&ch->ws, w);
		break;
	case _PULSE_CODE_DISCONNECT:
		ch->st.gone += gw_app_drop_client(&ch->ws, p->scoid);
		ConnectDetach(p->scoid);
		break;
	case PULSE_NEWS:
		ch->posted = false;
		answer_held(ch);
		break;
	default:
		break;
	}
}

/* ZW_GW_WAIT, len bytes received. Lock held. */
static void
on_wait(struct gw_chan *ch, rcvid_t rcvid, int32_t scoid,
    const zw_gw_wait_t *req, size_t len)
{
	zw_gw_wait_reply_t rep;
	uint32_t after;

	ch->st.waits++;
	if (gw_app_wait_check(req, len) != 0) {
		ch->st.rejected++;
		MsgError(rcvid, EINVAL);
		return;
	}
	after = gw_app_wait_after(ch->ring, req);
	if (gw_app_wait_reply(ch->ring, gw_bus_up(ch->gw), req, &after, &rep)) {
		ch->st.replies++;
		MsgReply(rcvid, EOK, &rep, sizeof(rep));
		return;
	}
	if (gw_app_park(&ch->ws, rcvid, scoid, req, after) == NULL) {
		ch->st.rejected++;
		MsgError(rcvid, EBUSY);
		return;
	}
	ch->st.held++;
}

/*
 * ZW_GW_SEND, len bytes received. Lock held. A frame that did not go out
 * on an open bus is answered ENETDOWN too; the gateway logs the port's
 * own error.
 */
static void
on_send(struct gw_chan *ch, rcvid_t rcvid, const zw_gw_send_t *msg, size_t len)
{
	struct gw_frame f;
	enum gw_bus bus;
	int error;

	ch->st.sends++;
	error = gw_app_send_check(msg, len, &bus, &f);
	if (error == 0 && gw_send(ch->gw, bus, &f) != 0)
		error = ENETDOWN;
	if (error != 0) {
		ch->st.rejected++;
		MsgError(rcvid, error);
		return;
	}
	ch->st.sent++;
	MsgReply(rcvid, EOK, NULL, 0);
}

/* Lock held. */
static void
on_msg(struct gw_chan *ch, rcvid_t rcvid, const union chan_msg *msg,
    const struct _msg_info *info)
{
	size_t len = info->msglen > 0 ? (size_t)info->msglen : 0;

	if (len < sizeof(msg->type)) {
		ch->st.rejected++;
		MsgError(rcvid, EINVAL);
		return;
	}
	switch (msg->type) {
	case _IO_CONNECT:
		/* name_open(). */
		MsgReply(rcvid, EOK, NULL, 0);
		return;
	case ZW_GW_WAIT:
		on_wait(ch, rcvid, info->scoid, &msg->wait, len);
		return;
	case ZW_GW_SEND:
		on_send(ch, rcvid, &msg->send, len);
		return;
	default:
		ch->st.rejected++;
		MsgError(rcvid, ENOSYS);
		return;
	}
}

/*
 * Receives on the channel until gw_chan_stop(). Each message and pulse is
 * handled with the lock held; no reply waits for anything. Returns 0
 * after gw_chan_stop(), or the errno of a failed MsgReceive().
 */
int
gw_chan_run(struct gw_chan *ch)
{
	struct _msg_info info;
	union chan_msg msg;
	rcvid_t rcvid;
	int error;

	gw_qnx_logf(GW_LOG_INFO, "app channel %s: open", ch->name);
	for (;;) {
		rcvid = MsgReceive(ch->att->chid, &msg, sizeof(msg), &info);
		if (rcvid == -1) {
			error = errno;
			if (error == EINTR)
				continue;
			gw_qnx_logf(GW_LOG_ERROR, "app channel %s: receive: %s",
			    ch->name, strerror(error));
			return (error);
		}
		if (rcvid == 0 && msg.pulse.code == PULSE_STOP)
			return (0);
		pthread_mutex_lock(ch->lock);
		if (rcvid == 0)
			on_pulse(ch, &msg.pulse);
		else
			on_msg(ch, rcvid, &msg, &info);
		pthread_mutex_unlock(ch->lock);
	}
}

/* Logs the channel's counters. Lock held. */
void
gw_chan_dump(const struct gw_chan *ch)
{
	const struct gw_chan_stats *s = &ch->st;

	gw_qnx_logf(GW_LOG_INFO,
	    "app channel %s: waits %lu, held %lu, replies %lu, sends %lu, "
	    "sent %lu, rejected %lu, unblocked %lu, gone %lu, waiting %u",
	    ch->name, (unsigned long)s->waits, (unsigned long)s->held,
	    (unsigned long)s->replies, (unsigned long)s->sends,
	    (unsigned long)s->sent, (unsigned long)s->rejected,
	    (unsigned long)s->unblocked, (unsigned long)s->gone, ch->ws.n);
}
