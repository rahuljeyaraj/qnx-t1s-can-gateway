/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The state the body node's tasks share, and the tasks themselves.
 *
 *   net      main.c     reads the L2 TAP file descriptor and applies the
 *                       frames to the shared state
 *   status   main.c     sends BODY_STATUS, drives the status LED, reads
 *                       the self-test button, logs the counters
 *   light    light.c    renders the pixel chain
 *   needle   needle.c   homes the needle, then moves it to the speed
 *   vent     vent.c     moves the vent flap
 *   console  console.c  reads commands from the USB console
 *   selftest console.c  walks every output, only while it runs
 *
 * ESP-IDF code.
 */

#ifndef BODY_NODE_H
#define BODY_NODE_H

#include <stdbool.h>
#include <stdint.h>

#include "body.h"
#include "body_out.h"
#include "esp_err.h"

/* What became of the 10BASE-T1S interface. */
enum body_net_state {
	BODY_NET_STARTING, /* not tried yet */
	BODY_NET_ABSENT,   /* the MAC-PHY did not answer: no Click */
	BODY_NET_FAILED,   /* the MAC-PHY answered, a later step failed */
	BODY_NET_UP	   /* running */
};

/*
 * Every field is guarded by body_node_lock(). The self-test fields
 * override what the frames ask for while they are set.
 */
struct body_node {
	struct body b;

	/* The self-test's outputs. */
	bool test_px;
	struct body_px px[BODY_PX_N];
	bool test_vent;
	int32_t vent_ddeg;
	bool test_needle;
	int32_t needle_steps;
	bool test_led;
	bool led_on;
	bool test_running;

	/* Asked for by the console, done by the needle task. */
	bool home_req;

	/* Written by the output tasks. */
	struct body_shown shown;
	bool homed;	    /* the needle has found its zero stop */
	int32_t needle_pos; /* steps from zero */
	uint32_t px_ma;	    /* estimated current of the pixels shown */

	enum body_net_state net;
	bool link; /* the PHY reports the link up */
};

extern struct body_node body_node;

void body_node_lock(void);
void body_node_unlock(void);
uint32_t body_now_ms(void);
enum body_rx body_node_rx(const struct gw_frame *f);

esp_err_t body_light_start(void);
esp_err_t body_needle_start(void);
esp_err_t body_vent_start(void);
esp_err_t body_console_start(void);
bool body_selftest_start(const char *part);
void body_print_status(void);

#endif /* BODY_NODE_H */
