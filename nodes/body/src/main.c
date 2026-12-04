/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The body node: a Seeed XIAO ESP32S3 with a Two-Wire ETH Click on
 * 10BASE-T1S, the bus's PLCA coordinator. It shows the cabin light and
 * the hazard lights on a WS2812 chain from LIGHT_CMD, moves the vent flap
 * from VENT_CMD and the speed needle from CHASSIS_SPEED, and reports what
 * it shows in BODY_STATUS. The frames are in body.c, the arithmetic of
 * the outputs in body_out.c; this file holds the shared state, the net
 * and status tasks, and the start-up. node.h lists every task.
 *
 * The outputs and the console come up before the network. Without a
 * Click the node logs that, and the outputs, the console and the
 * self-test keep running, so the wiring can be checked on its own.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#include "body.h"
#include "body_eth.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gw_frame.h"
#include "net.h"
#include "node.h"
#include "sdkconfig.h"

#define RX_BUF_LEN	 1536 /* a whole Ethernet frame */
#define NET_STACK	 4096
#define NET_PRIO	 7
#define NET_RETRY_MS	 100
#define STATUS_PERIOD_MS 20
#define STATUS_STACK	 4096
#define STATUS_PRIO	 4
/* The status LED: steady with the link up, blinking without it. */
#define LED_SLOW_MS 1000
#define LED_FAST_MS 200
/* The button must read pressed this many periods in a row. */
#define BUTTON_TICKS 3
#if CONFIG_BODY_LED_ACTIVE_LOW
#define LED_ON_LEVEL 0
#else
#define LED_ON_LEVEL 1
#endif

static const char tag[] = "body";

struct body_node body_node;
static SemaphoreHandle_t node_mtx;
static struct body_eth eth;
/* Set once by app_main() when the network is up. */
static volatile int tap_fd = -1;

/* Receive counters, written by the net task, read for the log only. */
static volatile uint32_t rx_err[BODY_ETH_N];
static volatile uint32_t rx_other_bus;
static uint32_t tx_ok, tx_err;

void
body_node_lock(void)
{
	xSemaphoreTake(node_mtx, portMAX_DELAY);
}

void
body_node_unlock(void)
{
	xSemaphoreGive(node_mtx);
}

uint32_t
body_now_ms(void)
{
	return ((uint32_t)(esp_timer_get_time() / 1000));
}

static void
log_rx(enum body_rx r, const struct gw_frame *f, bool light_was_fresh,
    bool speed_was_fresh)
{
	switch (r) {
	case BODY_RX_LIGHT:
		if (!light_was_fresh)
			ESP_LOGI(tag, "LIGHT_CMD: %u %u %u at %u %%, hazard %u",
			    f->data[BODY_LIGHT_R], f->data[BODY_LIGHT_G],
			    f->data[BODY_LIGHT_B], f->data[BODY_LIGHT_BRIGHT],
			    f->data[BODY_LIGHT_HAZARD]);
		break;
	case BODY_RX_SPEED:
		if (!speed_was_fresh)
			ESP_LOGI(tag, "CHASSIS_SPEED arriving");
		break;
	case BODY_RX_BAD:
		ESP_LOGW(tag, "malformed frame 0x%03x, %u bytes",
		    (unsigned)f->id, f->len);
		break;
	case BODY_RX_VENT:
	case BODY_RX_GW_STATUS:
	case BODY_RX_OTHER:
		break;
	}
}

/*
 * Applies one frame to the shared state, as the net task does for the
 * frames from the bus, and logs what is worth a line. Called by the net
 * task and by the console. Returns what the frame was.
 */
enum body_rx
body_node_rx(const struct gw_frame *f)
{
	uint32_t now = body_now_ms();
	bool light_fresh, speed_fresh;
	enum body_rx r;

	body_node_lock();
	light_fresh = body_light_fresh(&body_node.b, now);
	speed_fresh = body_speed_fresh(&body_node.b, now);
	r = body_rx(&body_node.b, f, now);
	body_node_unlock();
	log_rx(r, f, light_fresh, speed_fresh);
	return (r);
}

/* body_eth_decode() callback. */
static void
rx_frame(void *arg, const struct gw_frame *f)
{
	(void)arg;
	body_node_rx(f);
}

static void
net_task(void *arg)
{
	static uint8_t buf[RX_BUF_LEN];
	uint32_t other;
	enum body_eth_err r;
	ssize_t n;

	(void)arg;
	for (;;) {
		n = read(tap_fd, buf, sizeof(buf));
		if (n < 0) {
			ESP_LOGW(tag, "L2 TAP read: errno %d", errno);
			vTaskDelay(pdMS_TO_TICKS(NET_RETRY_MS));
			continue;
		}
		other = 0;
		r = body_eth_decode(&eth, buf, (size_t)n, rx_frame, NULL,
		    &other);
		rx_err[r]++;
		rx_other_bus += other;
	}
}

static void
send_status(const struct gw_frame *f)
{
	uint8_t buf[BODY_ETH_MAX_LEN];
	size_t n;

	if (tap_fd < 0)
		return;
	n = body_eth_encode(&eth, f, buf, sizeof(buf));
	if (n != 0 && write(tap_fd, buf, n) == (ssize_t)n) {
		tx_ok++;
		return;
	}
	/* The counter goes in the log; one line here is enough. */
	if (tx_err++ == 0)
		ESP_LOGW(tag, "BODY_STATUS not sent: errno %d", errno);
}

static const char *
net_name(enum body_net_state s, bool link)
{
	switch (s) {
	case BODY_NET_STARTING:
		return ("starting");
	case BODY_NET_ABSENT:
		return ("Click absent");
	case BODY_NET_FAILED:
		return ("set-up failed");
	case BODY_NET_UP:
		return (link ? "link up" : "link down");
	}
	return ("?");
}

/*
 * Prints the node's state and counters, for the console's "status"
 * command and the periodic log.
 */
void
body_print_status(void)
{
	struct body_node s;
	uint32_t now = body_now_ms();

	body_node_lock();
	s = body_node;
	body_node_unlock();
	ESP_LOGI(tag,
	    "t1s: %s | light %u %u %u at %u %% hazard %u (%s), %lu mA | "
	    "vent %u %% (cmd %u) | needle %u km/h (cmd %u.%u)%s | gw %s",
	    net_name(s.net, s.link), s.b.light.r, s.b.light.g, s.b.light.b,
	    s.b.light.bright, s.b.light.hazard ? 1U : 0U,
	    body_light_fresh(&s.b, now) ? "fresh" : "held",
	    (unsigned long)s.px_ma, s.shown.vent_pct, s.b.vent_pct,
	    s.shown.speed_kmh, s.b.speed_dkmh / 10U, s.b.speed_dkmh % 10U,
	    s.homed ? "" : " homing",
	    body_gw_fresh(&s.b, now) ? "heard" : "silent");
	ESP_LOGI(tag,
	    "rx light %lu vent %lu speed %lu (cut %lu) gw %lu other %lu "
	    "bad %lu | eth ok %lu short %lu type %lu self %lu acf %lu "
	    "bus %lu | tx ok %lu err %lu",
	    (unsigned long)s.b.st.light, (unsigned long)s.b.st.vent,
	    (unsigned long)s.b.st.speed, (unsigned long)s.b.st.speed_cut,
	    (unsigned long)s.b.st.gw_status, (unsigned long)s.b.st.other,
	    (unsigned long)s.b.st.bad, (unsigned long)rx_err[BODY_ETH_OK],
	    (unsigned long)rx_err[BODY_ETH_SHORT],
	    (unsigned long)rx_err[BODY_ETH_TYPE],
	    (unsigned long)rx_err[BODY_ETH_SELF],
	    (unsigned long)rx_err[BODY_ETH_ACF], (unsigned long)rx_other_bus,
	    (unsigned long)tx_ok, (unsigned long)tx_err);
}

static void
led_set(bool on)
{
	if (CONFIG_BODY_PIN_LED < 0)
		return;
	gpio_set_level(CONFIG_BODY_PIN_LED, on ? LED_ON_LEVEL : !LED_ON_LEVEL);
}

static bool
button_down(void)
{
	if (CONFIG_BODY_PIN_BUTTON < 0)
		return (false);
	return (gpio_get_level(CONFIG_BODY_PIN_BUTTON) == 0);
}

/*
 * The status task: BODY_STATUS when it is due, the status LED, the
 * self-test button and the periodic log.
 */
static void
status_task(void *arg)
{
	TickType_t wake = xTaskGetTickCount();
	uint32_t now, log_ms, blink;
	unsigned held = 0;
	struct gw_frame f;
	bool due, led, up;

	(void)arg;
	log_ms = body_now_ms();
	for (;;) {
		vTaskDelayUntil(&wake, pdMS_TO_TICKS(STATUS_PERIOD_MS));
		now = body_now_ms();

		body_node_lock();
		due = body_status(&body_node.b, now, &body_node.shown, &f);
		up = body_node.net == BODY_NET_UP && body_node.link;
		if (body_node.test_led)
			led = body_node.led_on;
		else {
			blink = body_node.test_running ? LED_FAST_MS :
							 LED_SLOW_MS;
			led = up || now % blink < blink / 2;
		}
		body_node_unlock();
		if (due)
			send_status(&f);
		led_set(led);

		if (button_down()) {
			if (++held == BUTTON_TICKS &&
			    !body_selftest_start("all"))
				ESP_LOGW(tag, "self-test already running");
		} else
			held = 0;

		if (CONFIG_BODY_LOG_S > 0 &&
		    now - log_ms >= CONFIG_BODY_LOG_S * 1000U) {
			log_ms = now;
			body_print_status();
		}
	}
}

static esp_err_t
local_io_init(void)
{
	gpio_config_t io = { 0 };
	esp_err_t err;

	if (CONFIG_BODY_PIN_LED >= 0) {
		io.pin_bit_mask = 1ULL << CONFIG_BODY_PIN_LED;
		io.mode = GPIO_MODE_OUTPUT;
		err = gpio_config(&io);
		if (err != ESP_OK)
			return (err);
		led_set(false);
	}
	if (CONFIG_BODY_PIN_BUTTON >= 0) {
		io.pin_bit_mask = 1ULL << CONFIG_BODY_PIN_BUTTON;
		io.mode = GPIO_MODE_INPUT;
		io.pull_up_en = GPIO_PULLUP_ENABLE;
		err = gpio_config(&io);
		if (err != ESP_OK)
			return (err);
	}
	return (ESP_OK);
}

static void
check(esp_err_t err, const char *what)
{
	if (err != ESP_OK)
		ESP_LOGE(tag, "%s: %s", what, esp_err_to_name(err));
}

void
app_main(void)
{
	static const struct body_cfg cfg = {
		.light_timeout_ms = CONFIG_BODY_LIGHT_TIMEOUT_MS,
		.speed_timeout_ms = CONFIG_BODY_SPEED_TIMEOUT_MS,
		.gw_timeout_ms = CONFIG_BODY_GW_TIMEOUT_MS,
		.status_ms = CONFIG_BODY_STATUS_MS,
	};
	uint8_t mac[BODY_ETH_ADDR_LEN], dst[BODY_ETH_ADDR_LEN];
	enum body_net_state net;
	int fd = -1;

	node_mtx = xSemaphoreCreateMutex();
	if (node_mtx == NULL)
		abort();
	body_init(&body_node.b, &cfg, body_now_ms());
	body_node.net = BODY_NET_STARTING;
	ESP_LOGI(tag, "body node: PLCA ID %d of %d, MAC %s",
	    CONFIG_BODY_PLCA_ID, CONFIG_BODY_PLCA_COUNT, CONFIG_BODY_MAC);

	check(local_io_init(), "status LED and button");
	check(body_light_start(), "pixels");
	check(body_vent_start(), "vent servo");
	check(body_needle_start(), "needle");
	check(body_console_start(), "console");
	if (xTaskCreate(status_task, "status", STATUS_STACK, NULL, STATUS_PRIO,
		NULL) != pdPASS)
		abort();

	if (!body_parse_mac(CONFIG_BODY_MAC, mac) ||
	    !body_parse_mac(CONFIG_BODY_ACF_DST, dst)) {
		ESP_LOGE(tag, "bad MAC address setting: no 10BASE-T1S");
		net = BODY_NET_FAILED;
	} else {
		body_eth_init(&eth, dst, mac, CONFIG_BODY_ACF_BUS_ID);
		net = body_net_start(mac, dst, &fd);
	}
	if (net == BODY_NET_UP) {
		tap_fd = fd;
		if (xTaskCreate(net_task, "net", NET_STACK, NULL, NET_PRIO,
			NULL) != pdPASS)
			abort();
	} else
		ESP_LOGW(tag,
		    "no 10BASE-T1S; the outputs, the console and "
		    "the self-test keep running");
	body_node_lock();
	body_node.net = net;
	body_node_unlock();
}
