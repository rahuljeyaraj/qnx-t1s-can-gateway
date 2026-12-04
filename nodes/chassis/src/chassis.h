/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The chassis node's logic: the steering potentiometer, the speed knob
 * (a rotary encoder with a push button), the frames the node sends and
 * reads, the front-axle servo and its hold on a lost command. It includes
 * only standard C headers, so the host tests build it as well as the
 * firmware. The sketch (main.cpp) feeds it ADC readings, encoder counts,
 * button levels, received frames and the time, and drives the servo and
 * the CAN controller from what it returns.
 *
 * Angles are in 0.1 degrees (ddeg), speeds in 0.1 km/h (dkmh). Times are
 * milliseconds from a free-running 32-bit counter, such as the Arduino
 * millis(). Differences are taken modulo 2^32, so the node keeps working
 * when the counter wraps.
 *
 * Nothing here is thread-safe, except that chassis_quad_edge() may run in
 * an interrupt handler while the loop reads the count through
 * chassis_quad_count(). The sketch calls every other function from its
 * loop.
 */

#ifndef CHASSIS_H
#define CHASSIS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The frames, from the project's demo catalogue (its own identifiers, not
 * a standard). All use 11-bit identifiers.
 */
#define CHASSIS_ID_WHEEL_CMD  0x240 /* in: the wheel angle to apply */
#define CHASSIS_ID_HAND_WHEEL 0x320 /* out: the knob angle, classic */
#define CHASSIS_ID_SPEED      0x330 /* out: speed, CAN FD with BRS */
#define CHASSIS_ID_GW_STATUS  0x7f0 /* in: the gateway's bus bits */

/* Lengths sent, and the shortest accepted on receive. */
#define CHASSIS_WHEEL_CMD_LEN  4
#define CHASSIS_HAND_WHEEL_LEN 4
#define CHASSIS_SPEED_LEN      16
#define CHASSIS_GW_STATUS_LEN  2

/* HAND_WHEEL byte 2. */
#define CHASSIS_HAND_ADC_VALID 0x01

/* Highest 12-bit ADC reading. */
#define CHASSIS_ADC_MAX 4095

/* The knob angle's range, and the wheel angle's, in 0.1 degrees. */
#define CHASSIS_KNOB_MAX_DDEG  1350
#define CHASSIS_WHEEL_MAX_DDEG 300

/* The speed's range, in 0.1 km/h. */
#define CHASSIS_SPEED_MAX_DKMH 1200

/* Longest CAN FD payload. */
#define CHASSIS_FRAME_MAX 64

/* Bits returned by chassis_events(), for the log. */
#define CHASSIS_EV_STALE   0x01 /* WHEEL_CMD stopped, the servo holds */
#define CHASSIS_EV_FRESH   0x02 /* WHEEL_CMD is arriving */
#define CHASSIS_EV_PUSH	   0x04 /* the push button set the speed to 0 */
#define CHASSIS_EV_ADC	   0x08 /* the potentiometer reading became valid */
#define CHASSIS_EV_NOADC   0x10 /* the potentiometer reading became invalid */
#define CHASSIS_EV_GATEWAY 0x20 /* GW_STATUS changed */

/* A CAN or CAN FD frame, sent or received. */
struct chassis_frame {
	uint32_t id;
	bool ext; /* 29-bit identifier */
	bool fd;  /* CAN FD format */
	bool brs; /* bit rate switch, CAN FD only */
	uint8_t len;
	uint8_t data[CHASSIS_FRAME_MAX];
};

/*
 * The node's settings. chassis_conf_init() fills in the defaults; the
 * sketch may change them before chassis_init().
 */
struct chassis_conf {
	/*
	 * Potentiometer. A reading outside adc_lo to adc_hi is "not valid":
	 * the wiper wire is open or short to a rail. The pot's ends sit at
	 * the rails, so adc_lo and adc_hi leave only the last count of its
	 * travel out.
	 */
	uint16_t adc_lo;
	uint16_t adc_hi;
	uint8_t pot_shift; /* low-pass: a new reading weighs 1 / 2^shift */
	uint16_t pot_ms;   /* time between potentiometer readings */
	/* Speed knob. */
	uint16_t detent_dkmh; /* speed change of one detent */
	uint16_t debounce_ms; /* the push button must hold this long */
	/* Frames. */
	uint16_t hand_ms;	 /* HAND_WHEEL period */
	uint16_t speed_ms;	 /* CHASSIS_SPEED period */
	uint16_t cmd_timeout_ms; /* no WHEEL_CMD for this long: hold */
	/*
	 * Servo. The pulse width is servo_center_us plus servo_us_per_deg
	 * for each degree of wheel angle, the other way if servo_invert.
	 * slew_ddeg_s is the fastest the servo is moved.
	 */
	uint16_t servo_center_us;
	uint16_t servo_us_per_deg;
	bool servo_invert;
	uint16_t slew_ddeg_s;
	/* Self-test sweep: the angle either side of 0, and its period. */
	uint16_t selftest_ddeg;
	uint16_t selftest_ms;
};

/*
 * A quadrature decoder for the speed knob's two contacts. Its count goes
 * up by one for each detent turned clockwise and down for each one turned
 * the other way, and wraps at 16 bits. chassis_quad_edge() may run in an
 * interrupt handler, as the one writer of the fields.
 */
struct chassis_quad {
	volatile uint8_t prev;	/* the last contact levels, A in bit 1 */
	volatile int8_t phase;	/* edges since the last detent */
	volatile int16_t count; /* detents */
	uint8_t edges_per_detent;
};

struct chassis_stats {
	uint32_t rx_cmd;    /* WHEEL_CMD used */
	uint32_t rx_repeat; /* WHEEL_CMD with the last counter: ignored */
	uint32_t rx_short;  /* a frame of ours, too short: dropped */
	uint32_t rx_other;  /* not a frame the node reads */
	uint32_t rx_gw;	    /* GW_STATUS */
};

struct chassis {
	const struct chassis_conf *conf;

	/* Potentiometer. */
	uint16_t pot_hist[3]; /* the last three readings, for the median */
	uint8_t pot_next;     /* where the next reading goes in pot_hist */
	uint32_t pot_acc;     /* filtered reading << pot_shift */
	bool pot_primed;      /* pot_acc holds a reading */
	uint16_t pot_raw;     /* last reading, unfiltered */
	uint16_t pot_filt;    /* filtered reading */
	bool pot_valid;
	int16_t knob_ddeg; /* the last angle from a valid reading */

	/* Speed knob. */
	int16_t enc_seen;  /* the quad count at the last chassis_encoder() */
	int16_t enc_count; /* detents since start, wrapping */
	uint16_t speed;	   /* dkmh */
	bool push_raw;	   /* last level: true = pressed */
	bool push_stable;  /* debounced level */
	uint32_t push_since_ms;

	/* Frames out. */
	uint32_t next_hand_ms;
	uint32_t next_speed_ms;
	uint8_t hand_count;
	uint8_t speed_count;

	/* WHEEL_CMD and the servo. */
	bool cmd_seen;	   /* a WHEEL_CMD arrived since start */
	bool stale;	   /* no WHEEL_CMD for cmd_timeout_ms, or none yet */
	uint8_t cmd_count; /* counter of the last WHEEL_CMD used */
	uint32_t cmd_ms;   /* when it arrived */
	int16_t target;	   /* the angle asked for, ddeg */
	int16_t applied;   /* the servo's angle now, ddeg */
	uint32_t slew_rem; /* remainder of the last step, so no time is lost */
	uint32_t tick_ms;  /* time of the last chassis_tick() */

	/* GW_STATUS. */
	bool gw_seen;
	uint8_t gw_bits;

	/* Self-test. */
	bool selftest;
	uint32_t selftest_ms;

	uint32_t events; /* CHASSIS_EV_* since chassis_events() */
	struct chassis_stats stats;
};

/*
 * True once now has reached the time when. Both are free-running
 * milliseconds; the answer is right while they are less than 2^31 ms
 * apart.
 */
static inline bool
chassis_due(uint32_t now, uint32_t when)
{
	return ((uint32_t)(now - when) < 0x80000000u);
}

/* Fills conf with the default settings. */
void chassis_conf_init(struct chassis_conf *conf);

/*
 * Starts the node at time now: speed 0, servo at the centre, and holding
 * (no WHEEL_CMD yet). conf must stay valid while c is in use.
 */
void chassis_init(struct chassis *c, const struct chassis_conf *conf,
    uint32_t now);

/*
 * Starts a decoder with the contacts at the levels a and b, true being
 * high. edges_per_detent is 4 for an encoder that gives a full
 * quadrature cycle for each detent.
 */
void chassis_quad_init(struct chassis_quad *q, uint8_t edges_per_detent, bool a,
    bool b);

/*
 * Takes the contact levels after an edge on either contact. Call it from
 * the pin interrupt. A change of both contacts at once, or a change of
 * neither, is a missed or bounced edge and counts for nothing.
 */
void chassis_quad_edge(struct chassis_quad *q, bool a, bool b);

/* The decoder's detent count. */
int16_t chassis_quad_count(const struct chassis_quad *q);

/*
 * Takes one potentiometer reading (0 to CHASSIS_ADC_MAX; larger values
 * count as the maximum). Call it every conf->pot_ms.
 */
void chassis_pot(struct chassis *c, uint16_t reading);

/*
 * Takes the decoder's detent count. Call it on every loop pass. The
 * speed changes by one detent's worth per count, between 0 and the
 * maximum.
 */
void chassis_encoder(struct chassis *c, int16_t count);

/*
 * Takes the push button's level at time now (true = pressed). Call it on
 * every loop pass, so the debounce sees each level. A debounced press
 * sets the speed to 0.
 */
void chassis_push(struct chassis *c, uint32_t now, bool pressed);

/*
 * Reads a received frame at time now. Returns true if it was one of the
 * node's frames and long enough to use.
 */
bool chassis_rx(struct chassis *c, uint32_t now, const struct chassis_frame *f);

/*
 * Runs the timers at time now: the WHEEL_CMD watchdog, the servo's slew
 * and the self-test sweep. Call it on every loop pass.
 */
void chassis_tick(struct chassis *c, uint32_t now);

/*
 * Fills f with the next frame due at time now and returns true, or
 * returns false if none is due. Call it until it returns false. A frame
 * goes out of the node's schedule whether or not it is sent, so frames
 * the CAN controller cannot take are dropped, not queued.
 */
bool chassis_tx(struct chassis *c, uint32_t now, struct chassis_frame *f);

/*
 * Turns the self-test on or off at time now. With it on, the servo
 * sweeps either side of the centre and WHEEL_CMD is ignored; turned off,
 * the servo holds where it is until the next WHEEL_CMD.
 */
void chassis_selftest(struct chassis *c, uint32_t now, bool on);

/* The servo pulse width for the servo's angle, in microseconds. */
uint16_t chassis_servo_us(const struct chassis *c);

/*
 * The node's status LED at time now: on while WHEEL_CMD arrives, slow
 * blink while the servo holds, fast blink if can_ok is false (the CAN
 * controller is not running).
 */
bool chassis_status_led(const struct chassis *c, uint32_t now, bool can_ok);

/* Returns the CHASSIS_EV_* bits raised since the last call, and clears them. */
uint32_t chassis_events(struct chassis *c);

#ifdef __cplusplus
}
#endif

#endif /* CHASSIS_H */
