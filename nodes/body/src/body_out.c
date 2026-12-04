/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The arithmetic behind the body node's outputs. See body_out.h.
 *
 * Portable C99: standard headers only.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "body.h"
#include "body_out.h"

/* The channel value v at brightness bright (0 to BODY_BRIGHT_MAX). */
static uint8_t
dim(uint8_t v, uint8_t bright)
{
	return ((uint8_t)((uint32_t)v * bright / BODY_BRIGHT_MAX));
}

/*
 * Fills px (BODY_PX_N pixels) with the light l: the dome in l's colour at
 * l's brightness, and both hazard rings amber while the hazard is on,
 * dark when it is off. The hazard rings do not follow the brightness, so
 * a dimmed cabin never hides them. The current limit is applied
 * separately, by body_px_cap().
 */
void
body_px_render(const struct body_light *l, struct body_px *px)
{
	struct body_px dome, ring;
	size_t i;

	dome.r = dim(l->r, l->bright);
	dome.g = dim(l->g, l->bright);
	dome.b = dim(l->b, l->bright);
	memset(&ring, 0, sizeof(ring));
	if (l->hazard) {
		ring.r = BODY_AMBER_R;
		ring.g = BODY_AMBER_G;
		ring.b = BODY_AMBER_B;
	}
	for (i = 0; i < BODY_PX_DOME; i++)
		px[i] = dome;
	for (i = BODY_PX_DOME; i < BODY_PX_N; i++)
		px[i] = ring;
}

static uint32_t
px_sum(const struct body_px *px, size_t n)
{
	uint32_t sum = 0;
	size_t i;

	for (i = 0; i < n; i++)
		sum += (uint32_t)px[i].r + px[i].g + px[i].b;
	return (sum);
}

/*
 * Estimated current in mA that n pixels draw for their colours, rounded
 * up. The few mA each pixel draws when dark are not counted.
 */
uint32_t
body_px_ma(const struct body_px *px, size_t n, const struct body_px_cfg *c)
{
	return ((px_sum(px, n) * c->ma_per_channel + 254) / 255);
}

/*
 * Scales all n pixels down by the same factor, if needed, so that
 * body_px_ma() stays within the limit. Pixels keep their hue, and a
 * frame with few pixels lit keeps its full brightness.
 */
void
body_px_cap(struct body_px *px, size_t n, const struct body_px_cfg *c)
{
	uint32_t sum, max;
	size_t i;

	if (c->ma_per_channel == 0)
		return;
	sum = px_sum(px, n);
	max = c->limit_ma * 255 / c->ma_per_channel;
	if (sum <= max)
		return;
	for (i = 0; i < n; i++) {
		px[i].r = (uint8_t)((uint32_t)px[i].r * max / sum);
		px[i].g = (uint8_t)((uint32_t)px[i].g * max / sum);
		px[i].b = (uint8_t)((uint32_t)px[i].b * max / sum);
	}
}

/*
 * The needle position, in steps from the zero stop, for a speed in 0.1
 * km/h. steps_full is the number of steps from 0 to the top of the dial,
 * BODY_SPEED_MAX_KMH. Speeds past the top give the top.
 */
int32_t
body_needle_steps(uint16_t dkmh, uint32_t steps_full)
{
	if (dkmh > BODY_SPEED_MAX_DKMH)
		dkmh = BODY_SPEED_MAX_DKMH;
	return (
	    (int32_t)(((uint32_t)dkmh * steps_full + BODY_SPEED_MAX_DKMH / 2) /
		BODY_SPEED_MAX_DKMH));
}

/* The speed in whole km/h, rounded, that the needle shows at pos. */
uint8_t
body_needle_kmh(int32_t pos, uint32_t steps_full)
{
	if (pos <= 0 || steps_full == 0)
		return (0);
	if ((uint32_t)pos >= steps_full)
		return (BODY_SPEED_MAX_KMH);
	return (
	    (uint8_t)(((uint32_t)pos * BODY_SPEED_MAX_KMH + steps_full / 2) /
		steps_full));
}

/* Sets up a needle at rest at the zero stop. */
void
body_needle_init(struct body_needle *n, int32_t vmax, int32_t accel)
{
	memset(n, 0, sizeof(*n));
	n->vmax = vmax < 1 ? 1 : vmax;
	n->accel = accel < 1 ? 1 : accel;
}

/* The steps it takes to stop from speed s, slowing by a each tick. */
static int32_t
brake_steps(int32_t s, int32_t a)
{
	int32_t sum = 0;

	for (s -= a; s > 0; s -= a)
		sum += s;
	return (sum);
}

/*
 * Moves the needle on by one tick and returns the steps to take in it,
 * negative towards zero.
 *
 * Towards the target, the speed rises by accel each tick up to vmax, and
 * falls again in time to stop on the target without passing it. A needle
 * that is moving away from a new target slows down at the same rate
 * before it turns. The speed is kept at one step a tick at least, so a
 * needle never stalls short of its target.
 */
int32_t
body_needle_tick(struct body_needle *n)
{
	int32_t d = n->target - n->pos;
	int32_t v = n->v, s, dist;

	s = v < 0 ? -v : v;
	if (v != 0 && (d == 0 || (v > 0) != (d > 0))) {
		s -= n->accel;
		if (s < 0)
			s = 0;
		v = n->v > 0 ? s : -s;
	} else if (d != 0) {
		dist = d < 0 ? -d : d;
		s += n->accel;
		if (s > n->vmax)
			s = n->vmax;
		while (s > 1 && s + brake_steps(s, n->accel) > dist)
			s--;
		if (s > dist)
			s = dist;
		v = d > 0 ? s : -s;
	} else
		v = 0;
	n->pos += v;
	/* The profile has slowed it down, so it stops on the target. */
	n->v = n->pos == n->target ? 0 : v;
	return (v);
}

/* The servo angle for an opening of pct % (0 to 100). */
int32_t
body_vent_ddeg(uint8_t pct, int32_t closed, int32_t open)
{
	if (pct > BODY_VENT_MAX)
		pct = BODY_VENT_MAX;
	return (closed + (open - closed) * pct / BODY_VENT_MAX);
}

/* The opening, rounded to a whole percent, at servo angle ddeg. */
uint8_t
body_vent_pct(int32_t ddeg, int32_t closed, int32_t open)
{
	int32_t span = open - closed, off = ddeg - closed, pct;

	if (span == 0)
		return (0);
	if (span < 0) {
		span = -span;
		off = -off;
	}
	if (off <= 0)
		return (0);
	if (off >= span)
		return (BODY_VENT_MAX);
	pct = (off * BODY_VENT_MAX + span / 2) / span;
	return ((uint8_t)pct);
}

/* Moves the flap at most step towards its target. */
void
body_vent_tick(struct body_vent *v)
{
	int32_t d = v->target - v->pos;

	if (d > v->step)
		d = v->step;
	else if (d < -v->step)
		d = -v->step;
	v->pos += d;
}

/*
 * The pulse width in microseconds for a servo angle of ddeg tenths of a
 * degree: us_min at 0 and us_max at BODY_SERVO_DDEG. Angles outside the
 * travel give its ends.
 */
uint32_t
body_servo_us(int32_t ddeg, uint32_t us_min, uint32_t us_max)
{
	if (ddeg < 0)
		ddeg = 0;
	if (ddeg > BODY_SERVO_DDEG)
		ddeg = BODY_SERVO_DDEG;
	if (us_max < us_min)
		return (us_min -
		    (us_min - us_max) * (uint32_t)ddeg / BODY_SERVO_DDEG);
	return (us_min + (us_max - us_min) * (uint32_t)ddeg / BODY_SERVO_DDEG);
}
