/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The arithmetic behind the body node's outputs, kept apart from the
 * drivers so the host tests can check it:
 *
 *   pixels  the colours of the WS2812 chain for a cabin light state,
 *           scaled down so that the chain stays within a current limit
 *   needle  speed to stepper position, and a speed profile that moves
 *           the needle a whole number of steps per tick, speeding up and
 *           slowing down at a set rate
 *   vent    opening to servo angle, moved at a set rate, and angle to
 *           servo pulse width
 *
 * Portable C99: standard headers only.
 */

#ifndef BODY_OUT_H
#define BODY_OUT_H

#include <stddef.h>
#include <stdint.h>

#include "body.h"

/*
 * The pixel chain, in the order the data passes through it: the dome
 * ring, then the left and the right hazard ring.
 */
#define BODY_PX_DOME  16
#define BODY_PX_RING  8
#define BODY_PX_LEFT  BODY_PX_DOME		    /* first left ring pixel */
#define BODY_PX_RIGHT (BODY_PX_DOME + BODY_PX_RING) /* first right one */
#define BODY_PX_N     (BODY_PX_DOME + 2 * BODY_PX_RING)

/* The hazard rings' colour, amber, before the current limit. */
#define BODY_AMBER_R 255
#define BODY_AMBER_G 100
#define BODY_AMBER_B 0

struct body_px {
	uint8_t r, g, b;
};

/*
 * The current limit. A WS2812 draws about ma_per_channel at full red,
 * green or blue each (hardware-facts: 20 mA a channel, 60 mA at full
 * white), in proportion to the value.
 */
struct body_px_cfg {
	uint32_t limit_ma;
	uint32_t ma_per_channel;
};

void body_px_render(const struct body_light *l, struct body_px *px);
uint32_t body_px_ma(const struct body_px *px, size_t n,
    const struct body_px_cfg *c);
void body_px_cap(struct body_px *px, size_t n, const struct body_px_cfg *c);

/*
 * The needle. pos and target are in motor steps from the zero stop; v is
 * the steps taken in the last tick, negative towards zero.
 */
struct body_needle {
	int32_t pos;
	int32_t target;
	int32_t v;
	int32_t vmax;  /* most steps in one tick, at least 1 */
	int32_t accel; /* most change of v from one tick to the next, >= 1 */
};

int32_t body_needle_steps(uint16_t dkmh, uint32_t steps_full);
uint8_t body_needle_kmh(int32_t pos, uint32_t steps_full);
void body_needle_init(struct body_needle *n, int32_t vmax, int32_t accel);
int32_t body_needle_tick(struct body_needle *n);

/*
 * The vent flap, in tenths of a degree of the servo's travel (0 to
 * BODY_SERVO_DDEG). closed and open are the angles for 0 % and 100 %, in
 * either order.
 */
#define BODY_SERVO_DDEG 1800

struct body_vent {
	int32_t pos;
	int32_t target;
	int32_t step; /* most movement in one tick, >= 1 */
};

int32_t body_vent_ddeg(uint8_t pct, int32_t closed, int32_t open);
uint8_t body_vent_pct(int32_t ddeg, int32_t closed, int32_t open);
void body_vent_tick(struct body_vent *v);
uint32_t body_servo_us(int32_t ddeg, uint32_t us_min, uint32_t us_max);

#endif /* BODY_OUT_H */
