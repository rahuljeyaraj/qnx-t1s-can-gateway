/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The body node's frames: what it takes from LIGHT_CMD, VENT_CMD,
 * CHASSIS_SPEED and GW_STATUS, and the BODY_STATUS frame it reports.
 *
 * Each command frame carries the whole wanted state, so a node that
 * restarts, or a bus that comes back, gets the full picture from the
 * next frame. When a command stops arriving, the node keeps the last
 * state it was given: the light keeps its colour, brightness and hazard
 * state, and the needle stays where it is. The time since the last frame
 * of each kind is kept for the log and the status LED only.
 *
 * Every time is a uint32_t count of milliseconds from a free-running
 * clock; differences are taken modulo 2^32, so the clock may wrap.
 *
 * No I/O: the caller passes the frames received and the time, and sends
 * the status frames these functions return.
 *
 * Portable C99: standard headers only, so the host tests build it as well
 * as the firmware.
 */

#ifndef BODY_H
#define BODY_H

#include <stdbool.h>
#include <stdint.h>

#include "gw_frame.h"

/*
 * CAN identifiers of the frames the node handles, all 11-bit. They are
 * this project's own demo catalogue, not a standard.
 */
#define BODY_ID_STATUS	  0x130 /* BODY_STATUS: sent by the node */
#define BODY_ID_LIGHT	  0x230 /* LIGHT_CMD: the cabin light */
#define BODY_ID_VENT	  0x232 /* VENT_CMD: the vent flap */
#define BODY_ID_SPEED	  0x330 /* CHASSIS_SPEED: the needle */
#define BODY_ID_GW_STATUS 0x7f0 /* GW_STATUS: the gateway's status */

/*
 * LIGHT_CMD, 6 bytes:
 *   bytes 0-2  red, green, blue of the dome ring, 0 to 255
 *   byte 3     brightness, 0 to 100
 *   byte 4     hazard: 1 lights the hazard rings, 0 turns them off
 *   byte 5     counter (not used by the node)
 */
#define BODY_LIGHT_LEN	  6
#define BODY_LIGHT_R	  0
#define BODY_LIGHT_G	  1
#define BODY_LIGHT_B	  2
#define BODY_LIGHT_BRIGHT 3
#define BODY_LIGHT_HAZARD 4
#define BODY_BRIGHT_MAX	  100

/*
 * VENT_CMD, 2 bytes:
 *   byte 0  vent opening, 0 to 100 %
 *   byte 1  counter (not used by the node)
 */
#define BODY_VENT_LEN 2
#define BODY_VENT_PCT 0
#define BODY_VENT_MAX 100

/*
 * CHASSIS_SPEED, 16 bytes, a CAN FD frame. The node reads only bytes 0
 * and 1, the speed in 0.1 km/h, 0 to BODY_SPEED_MAX_DKMH.
 */
#define BODY_SPEED_LEN	    16
#define BODY_SPEED_DKMH	    0
#define BODY_SPEED_MAX_DKMH 1200
#define BODY_SPEED_MAX_KMH  (BODY_SPEED_MAX_DKMH / 10)

/* GW_STATUS byte 0 (see the gateway's docs/usage.md). */
#define BODY_GW_STATUS_LEN 2
#define BODY_GW_CAN_UP	   0x01
#define BODY_GW_T1S_UP	   0x02

/*
 * BODY_STATUS, 8 bytes:
 *   bytes 0-2  red, green, blue applied to the dome ring
 *   byte 3     brightness applied, 0 to 100
 *   byte 4     hazard applied, 0 or 1
 *   byte 5     vent applied, 0 to 100 %
 *   byte 6     speed shown by the needle, km/h, 0 to 120
 *   byte 7     counter, one more in each frame, from 255 back to 0
 */
#define BODY_STATUS_LEN	    8
#define BODY_STATUS_R	    0
#define BODY_STATUS_G	    1
#define BODY_STATUS_B	    2
#define BODY_STATUS_BRIGHT  3
#define BODY_STATUS_HAZARD  4
#define BODY_STATUS_VENT    5
#define BODY_STATUS_SPEED   6
#define BODY_STATUS_COUNTER 7

/* The cabin light the node was last told to show. */
struct body_light {
	uint8_t r, g, b;
	uint8_t bright; /* 0 to BODY_BRIGHT_MAX */
	bool hazard;
};

/* Settings, all in milliseconds. */
struct body_cfg {
	uint32_t light_timeout_ms; /* LIGHT_CMD counts as lost after this */
	uint32_t speed_timeout_ms; /* CHASSIS_SPEED counts as lost after this */
	uint32_t gw_timeout_ms;	   /* GW_STATUS counts as lost after this */
	uint32_t status_ms;	   /* BODY_STATUS period */
};

/* What body_rx() made of a frame. */
enum body_rx {
	BODY_RX_LIGHT,	   /* a valid LIGHT_CMD, applied */
	BODY_RX_VENT,	   /* a valid VENT_CMD, applied */
	BODY_RX_SPEED,	   /* a valid CHASSIS_SPEED, applied */
	BODY_RX_GW_STATUS, /* a GW_STATUS, recorded */
	BODY_RX_OTHER,	   /* an identifier the node does not handle */
	BODY_RX_BAD	   /* one of the above, malformed: ignored */
};

/* Counters, for the log. */
struct body_stats {
	uint32_t light;	    /* valid LIGHT_CMD frames */
	uint32_t vent;	    /* valid VENT_CMD frames */
	uint32_t speed;	    /* valid CHASSIS_SPEED frames */
	uint32_t speed_cut; /* of those, above the top of the scale */
	uint32_t gw_status; /* GW_STATUS frames */
	uint32_t other;	    /* frames with other identifiers */
	uint32_t bad;	    /* malformed frames */
	uint32_t status;    /* BODY_STATUS frames made */
};

/* What the outputs show now, for BODY_STATUS. */
struct body_shown {
	uint8_t vent_pct;  /* the flap's position, 0 to 100 % */
	uint8_t speed_kmh; /* the needle's position, 0 to 120 km/h */
};

/* The node's state. Only the functions below change it. */
struct body {
	struct body_cfg cfg;

	struct body_light light;
	bool light_seen;
	uint32_t light_ms;

	uint8_t vent_pct;
	bool vent_seen;
	uint32_t vent_ms;

	uint16_t speed_dkmh;
	bool speed_seen;
	uint32_t speed_ms;

	uint8_t gw_flags; /* BODY_GW_* from the last GW_STATUS */
	bool gw_seen;
	uint32_t gw_ms;

	bool status_sent;
	uint32_t status_ms; /* when the next BODY_STATUS period started */
	uint8_t status_counter;

	struct body_stats st;
};

void body_init(struct body *b, const struct body_cfg *cfg, uint32_t now);
enum body_rx body_rx(struct body *b, const struct gw_frame *f, uint32_t now);
bool body_status(struct body *b, uint32_t now, const struct body_shown *shown,
    struct gw_frame *f);
bool body_light_fresh(const struct body *b, uint32_t now);
bool body_speed_fresh(const struct body *b, uint32_t now);
bool body_gw_fresh(const struct body *b, uint32_t now);

#endif /* BODY_H */
