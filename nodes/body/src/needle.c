/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The needle task: a NEMA 17 stepper behind an A4988 driver, its STEP
 * pulses from one RMT channel. Every NEEDLE_PERIOD_MS the speed profile
 * in body_out.c says how many steps to take, and the RMT channel sends
 * them evenly spread over NEEDLE_WINDOW_US, which ends before the next
 * tick.
 *
 * At start-up, and on the console's "home" command, the needle turns
 * slowly back by more than its whole travel, so it ends against the
 * printed zero stop wherever it started. The motor slips against the
 * stop at the driver's current limit, which is set low for this.
 *
 * ESP-IDF code.
 */

#include <stdbool.h>
#include <stdint.h>

#include "body_out.h"
#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "node.h"
#include "sdkconfig.h"

#define NEEDLE_PERIOD_MS 10
#define NEEDLE_WINDOW_US 9000
/* STEP high and low each at least 1 us (A4988 data sheet, timing). */
#define NEEDLE_PULSE_US 2
#define NEEDLE_RMT_HZ	(1000 * 1000)
#define NEEDLE_RMT_MEM	48 /* the smallest RMT block on the ESP32-S3 */
#define NEEDLE_STACK	3072
/* Above the other output tasks, so the steps keep an even pace. */
#define NEEDLE_PRIO 6

#define STEPS_FULL \
	(CONFIG_BODY_NEEDLE_STEPS_REV * CONFIG_BODY_NEEDLE_FULL_DEG / 360)
#if CONFIG_BODY_NEEDLE_HOME
#define STEPS_HOME \
	(CONFIG_BODY_NEEDLE_STEPS_REV * CONFIG_BODY_NEEDLE_HOME_DEG / 360)
#endif

static const char tag[] = "needle";

static rmt_channel_handle_t chan;
static rmt_encoder_handle_t enc;
/* The one symbol the RMT channel repeats; it must live until sent. */
static rmt_symbol_word_t sym;
static bool driver_on;

/* The A4988's EN input is active low. */
static void
driver_enable(bool on)
{
	gpio_set_level(CONFIG_BODY_PIN_EN, on ? 0 : 1);
	driver_on = on;
}

/*
 * Sends |steps| STEP pulses, towards the top of the dial if steps > 0.
 * The previous batch has ended (see wait_done()). Each pulse is low
 * first, which gives the DIR change its set-up time.
 */
static void
step_out(int32_t steps)
{
	uint32_t n = (uint32_t)(steps < 0 ? -steps : steps), period;
	rmt_transmit_config_t tx = { 0 };
	bool up = steps > 0;
	esp_err_t err;

	if (n == 0)
		return;
#if CONFIG_BODY_NEEDLE_INVERT
	up = !up;
#endif
	gpio_set_level(CONFIG_BODY_PIN_DIR, up ? 1 : 0);
	period = NEEDLE_WINDOW_US / n;
	if (period < 2 * NEEDLE_PULSE_US)
		period = 2 * NEEDLE_PULSE_US;
	sym.level0 = 0;
	sym.duration0 = period - NEEDLE_PULSE_US;
	sym.level1 = 1;
	sym.duration1 = NEEDLE_PULSE_US;
	tx.loop_count = (int)n;
	err = rmt_transmit(chan, enc, &sym, sizeof(sym), &tx);
	if (err != ESP_OK)
		ESP_LOGW(tag, "steps: %s", esp_err_to_name(err));
}

static void
wait_done(void)
{
	rmt_tx_wait_all_done(chan, pdMS_TO_TICKS(2 * NEEDLE_PERIOD_MS));
}

static void
publish(const struct body_needle *n, bool homed)
{
	body_node_lock();
	body_node.homed = homed;
	body_node.needle_pos = n->pos;
	body_node.shown.speed_kmh = homed ?
	    body_needle_kmh(n->pos, STEPS_FULL) :
	    0;
	body_node_unlock();
}

/*
 * Turns the needle back against the zero stop and calls that position
 * zero. Without homing, the position at start-up is zero.
 */
static void
home(struct body_needle *n)
{
#if CONFIG_BODY_NEEDLE_HOME
	TickType_t wake = xTaskGetTickCount();
	int32_t vmax = n->vmax;

	ESP_LOGI(tag, "homing against the zero stop");
	publish(n, false);
	n->pos = STEPS_HOME;
	n->target = 0;
	n->v = 0;
	n->vmax = CONFIG_BODY_NEEDLE_HOME_VMAX;
	driver_enable(true);
	while (n->pos != 0 || n->v != 0) {
		vTaskDelayUntil(&wake, pdMS_TO_TICKS(NEEDLE_PERIOD_MS));
		wait_done();
		step_out(body_needle_tick(n));
	}
	wait_done();
	n->vmax = vmax;
	ESP_LOGI(tag, "homed");
#else
	n->pos = 0;
	n->target = 0;
	n->v = 0;
	ESP_LOGI(tag, "no homing: the needle is taken to be at zero");
#endif
	publish(n, true);
}

static void
needle_task(void *arg)
{
	struct body_needle n;
	TickType_t wake;
	uint32_t moved_ms = 0, now;
	int32_t target, steps;
	bool do_home;

	(void)arg;
	body_needle_init(&n, CONFIG_BODY_NEEDLE_VMAX, CONFIG_BODY_NEEDLE_ACCEL);
	home(&n);
	wake = xTaskGetTickCount();
	for (;;) {
		vTaskDelayUntil(&wake, pdMS_TO_TICKS(NEEDLE_PERIOD_MS));
		body_node_lock();
		do_home = body_node.home_req;
		body_node.home_req = false;
		target = body_node.test_needle ?
		    body_node.needle_steps :
		    body_needle_steps(body_node.b.speed_dkmh, STEPS_FULL);
		body_node_unlock();
		if (do_home) {
			home(&n);
			wake = xTaskGetTickCount();
			continue;
		}

		n.target = target;
		wait_done();
		steps = body_needle_tick(&n);
		now = body_now_ms();
		if (steps != 0) {
			if (!driver_on)
				driver_enable(true);
			step_out(steps);
			moved_ms = now;
		} else if (driver_on && CONFIG_BODY_NEEDLE_IDLE_OFF_MS > 0 &&
		    now - moved_ms >= CONFIG_BODY_NEEDLE_IDLE_OFF_MS)
			driver_enable(false);
		publish(&n, true);
	}
}

/*
 * Sets up STEP, DIR and EN, with the driver off, and starts the needle
 * task, which homes the needle first. Called once from app_main().
 * Returns ESP_OK or the first error.
 */
esp_err_t
body_needle_start(void)
{
	gpio_config_t io = {
		.pin_bit_mask = 1ULL << CONFIG_BODY_PIN_DIR |
		    1ULL << CONFIG_BODY_PIN_EN,
		.mode = GPIO_MODE_OUTPUT,
	};
	rmt_tx_channel_config_t tc = {
		.clk_src = RMT_CLK_SRC_DEFAULT,
		.gpio_num = CONFIG_BODY_PIN_STEP,
		.mem_block_symbols = NEEDLE_RMT_MEM,
		.resolution_hz = NEEDLE_RMT_HZ,
		.trans_queue_depth = 2,
	};
	rmt_copy_encoder_config_t ec = {};
	esp_err_t err;

	gpio_set_level(CONFIG_BODY_PIN_EN, 1);
	gpio_set_level(CONFIG_BODY_PIN_DIR, 0);
	err = gpio_config(&io);
	if (err != ESP_OK)
		return (err);
	driver_enable(false);
	err = rmt_new_tx_channel(&tc, &chan);
	if (err != ESP_OK)
		return (err);
	err = rmt_new_copy_encoder(&ec, &enc);
	if (err != ESP_OK)
		return (err);
	err = rmt_enable(chan);
	if (err != ESP_OK)
		return (err);
	if (xTaskCreate(needle_task, "needle", NEEDLE_STACK, NULL, NEEDLE_PRIO,
		NULL) != pdPASS)
		return (ESP_ERR_NO_MEM);
	ESP_LOGI(tag, "STEP GPIO%d DIR GPIO%d EN GPIO%d, %d steps to 120 km/h",
	    CONFIG_BODY_PIN_STEP, CONFIG_BODY_PIN_DIR, CONFIG_BODY_PIN_EN,
	    STEPS_FULL);
	return (ESP_OK);
}
