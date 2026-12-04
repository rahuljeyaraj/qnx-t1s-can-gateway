/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The chassis node's logic; see chassis.h. The frame layouts are in
 * nodes/chassis/README.md.
 */

#include <string.h>

#include "chassis.h"

/* HAND_WHEEL: the knob angle big-endian, the flags, then a counter. */
#define HAND_OFF_ANGLE 0
#define HAND_OFF_FLAGS 2
#define HAND_OFF_COUNT 3

/* WHEEL_CMD: the wheel angle big-endian, a zero byte, then a counter. */
#define CMD_OFF_ANGLE 0
#define CMD_OFF_COUNT 3

/*
 * CHASSIS_SPEED: the speed and the encoder count big-endian, a counter,
 * three zero bytes, the applied wheel angle big-endian, six zero bytes.
 */
#define SPEED_OFF_SPEED	  0
#define SPEED_OFF_ENCODER 2
#define SPEED_OFF_COUNT	  4
#define SPEED_OFF_WHEEL	  8

/*
 * Larger shifts would make the wheel too slow to follow and could
 * overflow the filter's accumulator.
 */
#define POT_SHIFT_MAX 8

/*
 * The longest gap the servo is moved across in one tick. If the loop
 * stalls, the servo resumes where it was instead of jumping.
 */
#define TICK_MAX_MS 100

/* Status LED half-periods. */
#define LED_SLOW_MS 500
#define LED_FAST_MS 100

/* Milli-units of angle in one unit, for the slew's remainder. */
#define MILLI 1000

void
chassis_conf_init(struct chassis_conf *conf)
{
	memset(conf, 0, sizeof(*conf));
	/*
	 * A wiper at an end stop of a 270 degree pot reads 0 or 4095 at
	 * most; a wire that came off reads a rail all the time. Only the
	 * rails themselves count as not valid, which leaves the last
	 * count of travel out.
	 */
	conf->adc_lo = 1;
	conf->adc_hi = CHASSIS_ADC_MAX - 1;
	/* Each reading weighs 1/4 after the median: steady, yet it follows. */
	conf->pot_shift = 2;
	conf->pot_ms = 10;
	/* 2 km/h a detent. */
	conf->detent_dkmh = 20;
	conf->debounce_ms = 30;
	/* The catalogue's rates: 50 Hz and 20 Hz. */
	conf->hand_ms = 20;
	conf->speed_ms = 50;
	conf->cmd_timeout_ms = 300;
	/* An SG90-type servo turns about 10 microseconds a degree. */
	conf->servo_center_us = 1500;
	conf->servo_us_per_deg = 10;
	conf->servo_invert = false;
	/* 90 degrees a second, in 0.1 degrees. */
	conf->slew_ddeg_s = 900;
	conf->selftest_ddeg = CHASSIS_WHEEL_MAX_DDEG;
	conf->selftest_ms = 6000;
}

void
chassis_init(struct chassis *c, const struct chassis_conf *conf, uint32_t now)
{
	memset(c, 0, sizeof(*c));
	c->conf = conf;
	c->push_since_ms = now;
	c->next_hand_ms = now;
	c->next_speed_ms = now;
	/* No command yet: the servo holds the centre until one comes. */
	c->stale = true;
	c->tick_ms = now;
}

static const int8_t quad_step[16] = {
	/* prev 00 */ 0,
	1,
	-1,
	0,
	/* prev 01 */ -1,
	0,
	0,
	1,
	/* prev 10 */ 1,
	0,
	0,
	-1,
	/* prev 11 */ 0,
	-1,
	1,
	0,
};

static uint8_t
quad_levels(bool a, bool b)
{
	return ((uint8_t)((a ? 2 : 0) | (b ? 1 : 0)));
}

void
chassis_quad_init(struct chassis_quad *q, uint8_t edges_per_detent, bool a,
    bool b)
{
	q->prev = quad_levels(a, b);
	q->phase = 0;
	q->count = 0;
	q->edges_per_detent = edges_per_detent == 0 ? 1 : edges_per_detent;
}

void
chassis_quad_edge(struct chassis_quad *q, bool a, bool b)
{
	uint8_t cur;
	int8_t step, phase;

	cur = quad_levels(a, b);
	step = quad_step[(q->prev << 2) | cur];
	q->prev = cur;
	if (step == 0)
		return;
	phase = (int8_t)(q->phase + step);
	if (phase >= (int8_t)q->edges_per_detent) {
		phase = 0;
		q->count = (int16_t)((uint16_t)q->count + 1u);
	} else if (phase <= -(int8_t)q->edges_per_detent) {
		phase = 0;
		q->count = (int16_t)((uint16_t)q->count - 1u);
	}
	q->phase = phase;
}

int16_t
chassis_quad_count(const struct chassis_quad *q)
{
	return (q->count);
}

static uint16_t
median3(uint16_t a, uint16_t b, uint16_t c)
{
	if (a > b) {
		if (b >= c)
			return (b);
		return (a > c ? c : a);
	}
	if (a >= c)
		return (a);
	return (b > c ? c : b);
}

/*
 * Maps a filtered ADC reading to the knob angle: the full range of the
 * ADC is the pot's 270 degrees, with 0 in the middle. Rounded to the
 * nearest 0.1 degree.
 */
static int16_t
knob_angle(uint16_t reading)
{
	uint32_t span, num;

	span = 2u * CHASSIS_KNOB_MAX_DDEG;
	num = (uint32_t)reading * span * 2u + CHASSIS_ADC_MAX;
	return ((int16_t)((int32_t)(num / (2u * CHASSIS_ADC_MAX)) -
	    CHASSIS_KNOB_MAX_DDEG));
}

void
chassis_pot(struct chassis *c, uint16_t reading)
{
	unsigned shift;
	bool valid;
	uint16_t m;

	shift = c->conf->pot_shift;
	if (shift > POT_SHIFT_MAX)
		shift = POT_SHIFT_MAX;
	if (reading > CHASSIS_ADC_MAX)
		reading = CHASSIS_ADC_MAX;
	c->pot_raw = reading;
	if (!c->pot_primed) {
		c->pot_hist[0] = c->pot_hist[1] = c->pot_hist[2] = reading;
		c->pot_acc = (uint32_t)reading << shift;
		c->pot_primed = true;
	} else {
		c->pot_hist[c->pot_next] = reading;
		c->pot_next = (uint8_t)((c->pot_next + 1) % 3);
	}
	m = median3(c->pot_hist[0], c->pot_hist[1], c->pot_hist[2]);
	c->pot_acc = c->pot_acc - (c->pot_acc >> shift) + m;
	c->pot_filt = (uint16_t)(c->pot_acc >> shift);

	/* A reading that sits on a rail is a wire that is open or shorted. */
	valid = m >= c->conf->adc_lo && m <= c->conf->adc_hi;
	if (valid != c->pot_valid)
		c->events |= valid ? CHASSIS_EV_ADC : CHASSIS_EV_NOADC;
	c->pot_valid = valid;
	if (valid)
		c->knob_ddeg = knob_angle(c->pot_filt);
}

void
chassis_encoder(struct chassis *c, int16_t count)
{
	int16_t delta;
	int32_t speed;

	delta = (int16_t)((uint16_t)count - (uint16_t)c->enc_seen);
	c->enc_seen = count;
	if (delta == 0)
		return;
	c->enc_count = (int16_t)((uint16_t)c->enc_count + (uint16_t)delta);
	speed = (int32_t)c->speed + (int32_t)delta * c->conf->detent_dkmh;
	if (speed < 0)
		speed = 0;
	if (speed > CHASSIS_SPEED_MAX_DKMH)
		speed = CHASSIS_SPEED_MAX_DKMH;
	c->speed = (uint16_t)speed;
}

void
chassis_push(struct chassis *c, uint32_t now, bool pressed)
{
	if (pressed != c->push_raw) {
		c->push_raw = pressed;
		c->push_since_ms = now;
	}
	if (c->push_raw == c->push_stable ||
	    (uint32_t)(now - c->push_since_ms) < c->conf->debounce_ms)
		return;
	c->push_stable = c->push_raw;
	if (c->push_stable) {
		c->speed = 0;
		c->events |= CHASSIS_EV_PUSH;
	}
}

static int16_t
get_i16(const uint8_t *p)
{
	return ((int16_t)(((uint16_t)p[0] << 8) | p[1]));
}

static void
put_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

bool
chassis_rx(struct chassis *c, uint32_t now, const struct chassis_frame *f)
{
	int16_t angle;
	uint8_t counter;

	if (f->ext) {
		c->stats.rx_other++;
		return (false);
	}
	switch (f->id) {
	case CHASSIS_ID_WHEEL_CMD:
		if (f->len < CHASSIS_WHEEL_CMD_LEN) {
			c->stats.rx_short++;
			return (false);
		}
		/* The self-test owns the servo. */
		if (c->selftest)
			return (true);
		counter = f->data[CMD_OFF_COUNT];
		/*
		 * The counter goes up by one for each frame. The same
		 * counter again is a repeat of a frame, and must not keep
		 * the servo moving after the sender has gone.
		 */
		if (c->cmd_seen && counter == c->cmd_count) {
			c->stats.rx_repeat++;
			return (true);
		}
		angle = get_i16(&f->data[CMD_OFF_ANGLE]);
		if (angle > CHASSIS_WHEEL_MAX_DDEG)
			angle = CHASSIS_WHEEL_MAX_DDEG;
		if (angle < -CHASSIS_WHEEL_MAX_DDEG)
			angle = -CHASSIS_WHEEL_MAX_DDEG;
		c->target = angle;
		c->cmd_count = counter;
		c->cmd_ms = now;
		c->cmd_seen = true;
		if (c->stale) {
			c->stale = false;
			c->events |= CHASSIS_EV_FRESH;
		}
		c->stats.rx_cmd++;
		return (true);
	case CHASSIS_ID_GW_STATUS:
		if (f->len < CHASSIS_GW_STATUS_LEN) {
			c->stats.rx_short++;
			return (false);
		}
		if (!c->gw_seen || c->gw_bits != f->data[0])
			c->events |= CHASSIS_EV_GATEWAY;
		c->gw_seen = true;
		c->gw_bits = f->data[0];
		c->stats.rx_gw++;
		return (true);
	default:
		c->stats.rx_other++;
		return (false);
	}
}

/* The self-test's target: a triangle wave from -selftest_ddeg to +. */
static int16_t
selftest_target(const struct chassis *c, uint32_t now)
{
	uint32_t period, half, p, x;
	int32_t amp;

	period = c->conf->selftest_ms;
	if (period < 2)
		return (0);
	half = period / 2;
	p = (uint32_t)(now - c->selftest_ms) % period;
	x = p < half ? p : period - p;
	amp = c->conf->selftest_ddeg;
	return ((int16_t)(-amp + (int32_t)((2 * (uint32_t)amp * x) / half)));
}

void
chassis_tick(struct chassis *c, uint32_t now)
{
	uint32_t dt, budget, step;
	int32_t diff;

	dt = (uint32_t)(now - c->tick_ms);
	if (dt > TICK_MAX_MS)
		dt = TICK_MAX_MS;
	c->tick_ms = now;

	if (c->selftest) {
		c->target = selftest_target(c, now);
	} else if (!c->stale &&
	    chassis_due(now, c->cmd_ms + c->conf->cmd_timeout_ms)) {
		/* The last position stays; the servo stops where it is. */
		c->stale = true;
		c->target = c->applied;
		c->slew_rem = 0;
		c->events |= CHASSIS_EV_STALE;
	}

	if (c->applied == c->target) {
		c->slew_rem = 0;
		return;
	}
	budget = c->conf->slew_ddeg_s * dt + c->slew_rem;
	step = budget / MILLI;
	c->slew_rem = budget % MILLI;
	diff = (int32_t)c->target - (int32_t)c->applied;
	if ((uint32_t)(diff < 0 ? -diff : diff) <= step) {
		c->applied = c->target;
		c->slew_rem = 0;
	} else if (diff > 0) {
		c->applied = (int16_t)(c->applied + (int32_t)step);
	} else {
		c->applied = (int16_t)(c->applied - (int32_t)step);
	}
}

/* Moves *next on by period ms, or to now + period if it has fallen behind. */
static void
advance(uint32_t *next, uint32_t now, uint16_t period)
{
	uint32_t p;

	p = period == 0 ? 1 : period;
	*next += p;
	if (chassis_due(now, *next))
		*next = now + p;
}

bool
chassis_tx(struct chassis *c, uint32_t now, struct chassis_frame *f)
{
	if (chassis_due(now, c->next_hand_ms)) {
		advance(&c->next_hand_ms, now, c->conf->hand_ms);
		memset(f, 0, sizeof(*f));
		f->id = CHASSIS_ID_HAND_WHEEL;
		f->len = CHASSIS_HAND_WHEEL_LEN;
		put_u16(&f->data[HAND_OFF_ANGLE], (uint16_t)c->knob_ddeg);
		f->data[HAND_OFF_FLAGS] = c->pot_valid ?
		    CHASSIS_HAND_ADC_VALID :
		    0;
		f->data[HAND_OFF_COUNT] = c->hand_count++;
		return (true);
	}
	if (chassis_due(now, c->next_speed_ms)) {
		advance(&c->next_speed_ms, now, c->conf->speed_ms);
		memset(f, 0, sizeof(*f));
		f->id = CHASSIS_ID_SPEED;
		f->fd = true;
		f->brs = true;
		f->len = CHASSIS_SPEED_LEN;
		put_u16(&f->data[SPEED_OFF_SPEED], c->speed);
		put_u16(&f->data[SPEED_OFF_ENCODER], (uint16_t)c->enc_count);
		f->data[SPEED_OFF_COUNT] = c->speed_count++;
		put_u16(&f->data[SPEED_OFF_WHEEL], (uint16_t)c->applied);
		return (true);
	}
	return (false);
}

void
chassis_selftest(struct chassis *c, uint32_t now, bool on)
{
	if (on == c->selftest)
		return;
	c->selftest = on;
	if (on) {
		c->selftest_ms = now;
		return;
	}
	/* Hold where the sweep stopped until a WHEEL_CMD comes. */
	c->target = c->applied;
	c->slew_rem = 0;
	c->stale = true;
	c->cmd_seen = false;
}

uint16_t
chassis_servo_us(const struct chassis *c)
{
	int32_t us, offset;

	offset = (int32_t)c->applied * c->conf->servo_us_per_deg / 10;
	if (c->conf->servo_invert)
		offset = -offset;
	us = (int32_t)c->conf->servo_center_us + offset;
	return ((uint16_t)(us < 0 ? 0 : us));
}

bool
chassis_status_led(const struct chassis *c, uint32_t now, bool can_ok)
{
	if (!can_ok)
		return (((now / LED_FAST_MS) & 1u) != 0);
	if (c->stale)
		return (((now / LED_SLOW_MS) & 1u) != 0);
	return (true);
}

uint32_t
chassis_events(struct chassis *c)
{
	uint32_t ev;

	ev = c->events;
	c->events = 0;
	return (ev);
}
