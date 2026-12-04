/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The body node's frames. See body.h for what it does.
 *
 * Portable C99: standard headers only.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "body.h"
#include "gw_frame.h"

/*
 * Sets up b for a node that has just started, at time now: the light
 * off, the vent shut, the speed 0, and nothing heard yet.
 */
void
body_init(struct body *b, const struct body_cfg *cfg, uint32_t now)
{
	memset(b, 0, sizeof(*b));
	b->cfg = *cfg;
	b->light_ms = now;
	b->vent_ms = now;
	b->speed_ms = now;
	b->gw_ms = now;
	b->status_ms = now;
}

/*
 * A frame the node uses must carry at least len bytes of data. Longer
 * frames are accepted and the extra bytes ignored; remote frames carry no
 * data and are refused.
 */
static bool
long_enough(const struct gw_frame *f, uint8_t len)
{
	return ((f->flags & GW_F_RTR) == 0 && f->len >= len);
}

static enum body_rx
rx_light(struct body *b, const struct gw_frame *f, uint32_t now)
{
	const uint8_t *d = f->data;

	if (!long_enough(f, BODY_LIGHT_LEN) ||
	    d[BODY_LIGHT_BRIGHT] > BODY_BRIGHT_MAX || d[BODY_LIGHT_HAZARD] > 1)
		return (BODY_RX_BAD);
	b->light.r = d[BODY_LIGHT_R];
	b->light.g = d[BODY_LIGHT_G];
	b->light.b = d[BODY_LIGHT_B];
	b->light.bright = d[BODY_LIGHT_BRIGHT];
	b->light.hazard = d[BODY_LIGHT_HAZARD] != 0;
	b->light_seen = true;
	b->light_ms = now;
	b->st.light++;
	return (BODY_RX_LIGHT);
}

static enum body_rx
rx_vent(struct body *b, const struct gw_frame *f, uint32_t now)
{
	if (!long_enough(f, BODY_VENT_LEN) ||
	    f->data[BODY_VENT_PCT] > BODY_VENT_MAX)
		return (BODY_RX_BAD);
	b->vent_pct = f->data[BODY_VENT_PCT];
	b->vent_seen = true;
	b->vent_ms = now;
	b->st.vent++;
	return (BODY_RX_VENT);
}

/* A speed above the top of the dial puts the needle at the top. */
static enum body_rx
rx_speed(struct body *b, const struct gw_frame *f, uint32_t now)
{
	uint16_t dkmh;

	if (!long_enough(f, BODY_SPEED_LEN))
		return (BODY_RX_BAD);
	dkmh = (uint16_t)(f->data[BODY_SPEED_DKMH] << 8 |
	    f->data[BODY_SPEED_DKMH + 1]);
	if (dkmh > BODY_SPEED_MAX_DKMH) {
		dkmh = BODY_SPEED_MAX_DKMH;
		b->st.speed_cut++;
	}
	b->speed_dkmh = dkmh;
	b->speed_seen = true;
	b->speed_ms = now;
	b->st.speed++;
	return (BODY_RX_SPEED);
}

static enum body_rx
rx_gw_status(struct body *b, const struct gw_frame *f, uint32_t now)
{
	if (!long_enough(f, BODY_GW_STATUS_LEN))
		return (BODY_RX_BAD);
	b->gw_flags = f->data[0];
	b->gw_seen = true;
	b->gw_ms = now;
	b->st.gw_status++;
	return (BODY_RX_GW_STATUS);
}

/*
 * Applies one frame received at time now. Frames with a 29-bit
 * identifier are not part of the catalogue and count as "other".
 *
 * Called from the node's receive task, and from the console for frames
 * typed by hand. Returns what the frame was.
 */
enum body_rx
body_rx(struct body *b, const struct gw_frame *f, uint32_t now)
{
	enum body_rx r;

	if ((f->flags & GW_F_EFF) != 0) {
		b->st.other++;
		return (BODY_RX_OTHER);
	}
	switch (f->id) {
	case BODY_ID_LIGHT:
		r = rx_light(b, f, now);
		break;
	case BODY_ID_VENT:
		r = rx_vent(b, f, now);
		break;
	case BODY_ID_SPEED:
		r = rx_speed(b, f, now);
		break;
	case BODY_ID_GW_STATUS:
		r = rx_gw_status(b, f, now);
		break;
	default:
		b->st.other++;
		return (BODY_RX_OTHER);
	}
	if (r == BODY_RX_BAD)
		b->st.bad++;
	return (r);
}

/*
 * Fills in f with a BODY_STATUS frame when one is due at time now: at
 * once after start-up, then once every status period. The light is the
 * last one commanded; the vent and the speed are what the outputs show,
 * from shown.
 *
 * Called from the node's status task. Returns true if f was filled in
 * and should be sent.
 */
bool
body_status(struct body *b, uint32_t now, const struct body_shown *shown,
    struct gw_frame *f)
{
	uint8_t speed;

	if (b->status_sent) {
		if (now - b->status_ms < b->cfg.status_ms)
			return (false);
		/* Keep the period, unless the caller fell a period behind. */
		b->status_ms += b->cfg.status_ms;
		if (now - b->status_ms >= b->cfg.status_ms)
			b->status_ms = now;
	} else
		b->status_ms = now;
	b->status_sent = true;

	speed = shown->speed_kmh;
	if (speed > BODY_SPEED_MAX_KMH)
		speed = BODY_SPEED_MAX_KMH;
	memset(f, 0, sizeof(*f));
	f->id = BODY_ID_STATUS;
	f->len = BODY_STATUS_LEN;
	f->data[BODY_STATUS_R] = b->light.r;
	f->data[BODY_STATUS_G] = b->light.g;
	f->data[BODY_STATUS_B] = b->light.b;
	f->data[BODY_STATUS_BRIGHT] = b->light.bright;
	f->data[BODY_STATUS_HAZARD] = b->light.hazard ? 1 : 0;
	f->data[BODY_STATUS_VENT] = shown->vent_pct > BODY_VENT_MAX ?
	    BODY_VENT_MAX :
	    shown->vent_pct;
	f->data[BODY_STATUS_SPEED] = speed;
	f->data[BODY_STATUS_COUNTER] = b->status_counter++;
	b->st.status++;
	return (true);
}

/* True if a LIGHT_CMD arrived less than the light timeout ago. */
bool
body_light_fresh(const struct body *b, uint32_t now)
{
	return (b->light_seen && now - b->light_ms < b->cfg.light_timeout_ms);
}

/* True if a CHASSIS_SPEED arrived less than the speed timeout ago. */
bool
body_speed_fresh(const struct body *b, uint32_t now)
{
	return (b->speed_seen && now - b->speed_ms < b->cfg.speed_timeout_ms);
}

/* True if a GW_STATUS arrived less than the gateway timeout ago. */
bool
body_gw_fresh(const struct body *b, uint32_t now)
{
	return (b->gw_seen && now - b->gw_ms < b->cfg.gw_timeout_ms);
}
