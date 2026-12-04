/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The light task: the WS2812 chain on one RMT channel, through
 * Espressif's led_strip component. Every LIGHT_PERIOD_MS it renders the
 * cabin light (or the self-test's pixels), applies the current limit and
 * sends the frame when it changed, and again every LIGHT_RESEND_MS so
 * that a pixel that caught a bad bit recovers.
 *
 * ESP-IDF code.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "body_out.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "node.h"
#include "sdkconfig.h"

#define LIGHT_PERIOD_MS 20
#define LIGHT_RESEND_MS 1000
#define LIGHT_STACK	3072
#define LIGHT_PRIO	5
/* WS2812 bits are 1.25 us long; 10 MHz gives the RMT 0.1 us steps. */
#define LIGHT_RMT_HZ (10 * 1000 * 1000)

static const char tag[] = "light";

static led_strip_handle_t strip;

static void
light_task(void *arg)
{
	static const struct body_px_cfg cap = {
		.limit_ma = CONFIG_BODY_PX_LIMIT_MA,
		.ma_per_channel = CONFIG_BODY_PX_MA_PER_CHANNEL,
	};
	struct body_px px[BODY_PX_N], shown[BODY_PX_N];
	TickType_t wake = xTaskGetTickCount();
	uint32_t sent_ms = 0, now;
	bool first = true;
	esp_err_t err;
	size_t i;

	(void)arg;
	for (;;) {
		vTaskDelayUntil(&wake, pdMS_TO_TICKS(LIGHT_PERIOD_MS));
		body_node_lock();
		if (body_node.test_px)
			memcpy(px, body_node.px, sizeof(px));
		else
			body_px_render(&body_node.b.light, px);
		body_node_unlock();
		body_px_cap(px, BODY_PX_N, &cap);

		now = body_now_ms();
		if (!first && memcmp(px, shown, sizeof(px)) == 0 &&
		    now - sent_ms < LIGHT_RESEND_MS)
			continue;
		for (i = 0; i < BODY_PX_N; i++)
			led_strip_set_pixel(strip, i, px[i].r, px[i].g,
			    px[i].b);
		err = led_strip_refresh(strip);
		if (err != ESP_OK && first)
			ESP_LOGE(tag, "refresh: %s", esp_err_to_name(err));
		memcpy(shown, px, sizeof(shown));
		sent_ms = now;
		first = false;
		body_node_lock();
		body_node.px_ma = body_px_ma(px, BODY_PX_N, &cap);
		body_node_unlock();
	}
}

/*
 * Sets up the pixel chain, all dark, and starts the light task. Called
 * once from app_main(). Returns ESP_OK or the first error.
 */
esp_err_t
body_light_start(void)
{
	led_strip_config_t sc = {
		.strip_gpio_num = CONFIG_BODY_PIN_PIXELS,
		.max_leds = BODY_PX_N,
		.led_model = LED_MODEL_WS2812,
		.color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
	};
	led_strip_rmt_config_t rc = {
		.clk_src = RMT_CLK_SRC_DEFAULT,
		.resolution_hz = LIGHT_RMT_HZ,
	};
	esp_err_t err;

	err = led_strip_new_rmt_device(&sc, &rc, &strip);
	if (err != ESP_OK)
		return (err);
	err = led_strip_clear(strip);
	if (err != ESP_OK)
		return (err);
	if (xTaskCreate(light_task, "light", LIGHT_STACK, NULL, LIGHT_PRIO,
		NULL) != pdPASS)
		return (ESP_ERR_NO_MEM);
	ESP_LOGI(tag, "%d pixels on GPIO%d, limit %d mA", BODY_PX_N,
	    CONFIG_BODY_PIN_PIXELS, CONFIG_BODY_PX_LIMIT_MA);
	return (ESP_OK);
}
