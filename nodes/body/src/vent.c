/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The vent task: the flap's servo on an LEDC channel at 50 Hz. Every
 * VENT_PERIOD_MS it moves the flap a step towards the opening VENT_CMD
 * asked for (or the self-test's angle), no faster than the set rate.
 *
 * The servo has no position feedback. At start-up the node sends the
 * shut position, and the servo goes there at its own speed.
 *
 * ESP-IDF code.
 */

#include <stdint.h>

#include "body_out.h"
#include "driver/ledc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "node.h"
#include "sdkconfig.h"

#define VENT_PERIOD_MS 20 /* one servo frame */
#define VENT_HZ	       50
#define VENT_BITS      LEDC_TIMER_14_BIT
#define VENT_FULL      (1U << 14)
#define VENT_FRAME_US  (1000000U / VENT_HZ)
#define VENT_STACK     2560
#define VENT_PRIO      5
#define VENT_MODE      LEDC_LOW_SPEED_MODE
#define VENT_TIMER     LEDC_TIMER_0
#define VENT_CHANNEL   LEDC_CHANNEL_0

static const char tag[] = "vent";

static uint32_t
duty(int32_t ddeg)
{
	uint32_t us = body_servo_us(ddeg, CONFIG_BODY_SERVO_MIN_US,
	    CONFIG_BODY_SERVO_MAX_US);

	return (us * VENT_FULL / VENT_FRAME_US);
}

static void
vent_task(void *arg)
{
	struct body_vent v = {
		.pos = CONFIG_BODY_VENT_CLOSED_DDEG,
		.target = CONFIG_BODY_VENT_CLOSED_DDEG,
		.step = CONFIG_BODY_VENT_RATE_DDEG_S * VENT_PERIOD_MS / 1000,
	};
	TickType_t wake = xTaskGetTickCount();
	int32_t last = v.pos;

	(void)arg;
	if (v.step < 1)
		v.step = 1;
	for (;;) {
		vTaskDelayUntil(&wake, pdMS_TO_TICKS(VENT_PERIOD_MS));
		body_node_lock();
		v.target = body_node.test_vent ?
		    body_node.vent_ddeg :
		    body_vent_ddeg(body_node.b.vent_pct,
			CONFIG_BODY_VENT_CLOSED_DDEG,
			CONFIG_BODY_VENT_OPEN_DDEG);
		body_node_unlock();

		body_vent_tick(&v);
		if (v.pos != last) {
			ledc_set_duty(VENT_MODE, VENT_CHANNEL, duty(v.pos));
			ledc_update_duty(VENT_MODE, VENT_CHANNEL);
			last = v.pos;
		}

		body_node_lock();
		body_node.shown.vent_pct = body_vent_pct(v.pos,
		    CONFIG_BODY_VENT_CLOSED_DDEG, CONFIG_BODY_VENT_OPEN_DDEG);
		body_node_unlock();
	}
}

/*
 * Sets up the servo's PWM at the shut position and starts the vent task.
 * Called once from app_main(). Returns ESP_OK or the first error.
 */
esp_err_t
body_vent_start(void)
{
	ledc_timer_config_t t = {
		.speed_mode = VENT_MODE,
		.duty_resolution = VENT_BITS,
		.timer_num = VENT_TIMER,
		.freq_hz = VENT_HZ,
		.clk_cfg = LEDC_AUTO_CLK,
	};
	ledc_channel_config_t c = {
		.gpio_num = CONFIG_BODY_PIN_VENT,
		.speed_mode = VENT_MODE,
		.channel = VENT_CHANNEL,
		.timer_sel = VENT_TIMER,
		.duty = duty(CONFIG_BODY_VENT_CLOSED_DDEG),
	};
	esp_err_t err;

	err = ledc_timer_config(&t);
	if (err != ESP_OK)
		return (err);
	err = ledc_channel_config(&c);
	if (err != ESP_OK)
		return (err);
	if (xTaskCreate(vent_task, "vent", VENT_STACK, NULL, VENT_PRIO, NULL) !=
	    pdPASS)
		return (ESP_ERR_NO_MEM);
	ESP_LOGI(tag, "servo on GPIO%d, shut %d, open %d (0.1 deg)",
	    CONFIG_BODY_PIN_VENT, CONFIG_BODY_VENT_CLOSED_DDEG,
	    CONFIG_BODY_VENT_OPEN_DDEG);
	return (ESP_OK);
}
