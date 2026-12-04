/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The console and the self-test.
 *
 * The console task reads one command a line from the USB port (the
 * XIAO's USB Serial/JTAG, the node's console). "help" lists them. The
 * light, hazard, vent and speed commands build the same frames the bus
 * carries and apply them as if they came from the bus, so the next frame
 * from the bus replaces them.
 *
 * The self-test walks every output in turn and logs what should be
 * seen, so the wiring can be checked without the bus. It runs in a task
 * of its own, from the "test" command or the self-test button, and
 * overrides the frames while it runs; at the end the outputs go back to
 * what the frames ask for.
 *
 * ESP-IDF code.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "body.h"
#include "body_out.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gw_frame.h"
#include "node.h"
#include "sdkconfig.h"

#define CONSOLE_STACK	 4096
#define CONSOLE_PRIO	 2
#define CONSOLE_LINE	 80
#define CONSOLE_BUF	 256
#define CONSOLE_RETRY_MS 200
#define TEST_STACK	 3072
#define TEST_PRIO	 3

/* Self-test pixels: a dim white for the chase, so the cap stays out. */
#define CHASE_LEVEL 64
#define CHASE_MS    150

#define STEPS_FULL \
	(CONFIG_BODY_NEEDLE_STEPS_REV * CONFIG_BODY_NEEDLE_FULL_DEG / 360)

static const char tag[] = "console";
static const char ttag[] = "test";

enum part { PART_ALL, PART_LED, PART_PX, PART_VENT, PART_NEEDLE, PART_N };

static const char *const part_names[PART_N] = { "all", "led", "px", "vent",
	"needle" };

static uint8_t local_counter;

static void
pause_ms(uint32_t ms)
{
	vTaskDelay(pdMS_TO_TICKS(ms));
}

static void
px_fill(uint8_t r, uint8_t g, uint8_t b, int from, int to)
{
	int i;

	body_node_lock();
	body_node.test_px = true;
	memset(body_node.px, 0, sizeof(body_node.px));
	for (i = from; i < to; i++) {
		body_node.px[i].r = r;
		body_node.px[i].g = g;
		body_node.px[i].b = b;
	}
	body_node_unlock();
}

static void
test_led(void)
{
	int i;

	ESP_LOGI(ttag, "status LED: three blinks");
	for (i = 0; i < 6; i++) {
		body_node_lock();
		body_node.test_led = true;
		body_node.led_on = (i % 2) == 0;
		body_node_unlock();
		pause_ms(400);
	}
	body_node_lock();
	body_node.test_led = false;
	body_node_unlock();
}

static void
test_px(void)
{
	static const struct {
		const char *name;
		uint8_t r, g, b;
	} colours[] = {
		{ "red", 255, 0, 0 },
		{ "green", 0, 255, 0 },
		{ "blue", 0, 0, 255 },
		{ "white", 255, 255, 255 },
	};
	size_t i;
	int p;

	for (i = 0; i < sizeof(colours) / sizeof(colours[0]); i++) {
		ESP_LOGI(ttag, "pixels: all %d %s (current limit applies)",
		    BODY_PX_N, colours[i].name);
		px_fill(colours[i].r, colours[i].g, colours[i].b, 0, BODY_PX_N);
		pause_ms(1000);
	}
	ESP_LOGI(ttag,
	    "pixels: one at a time, 0 to %d: dome 0-%d, left "
	    "ring %d-%d, right ring %d-%d",
	    BODY_PX_N - 1, BODY_PX_DOME - 1, BODY_PX_LEFT,
	    BODY_PX_LEFT + BODY_PX_RING - 1, BODY_PX_RIGHT,
	    BODY_PX_RIGHT + BODY_PX_RING - 1);
	for (p = 0; p < BODY_PX_N; p++) {
		px_fill(CHASE_LEVEL, CHASE_LEVEL, CHASE_LEVEL, p, p + 1);
		pause_ms(CHASE_MS);
	}
	ESP_LOGI(ttag, "pixels: dome white");
	px_fill(255, 255, 255, 0, BODY_PX_DOME);
	pause_ms(1000);
	ESP_LOGI(ttag, "pixels: left hazard ring amber");
	px_fill(BODY_AMBER_R, BODY_AMBER_G, BODY_AMBER_B, BODY_PX_LEFT,
	    BODY_PX_LEFT + BODY_PX_RING);
	pause_ms(1000);
	ESP_LOGI(ttag, "pixels: right hazard ring amber");
	px_fill(BODY_AMBER_R, BODY_AMBER_G, BODY_AMBER_B, BODY_PX_RIGHT,
	    BODY_PX_RIGHT + BODY_PX_RING);
	pause_ms(1000);
	body_node_lock();
	body_node.test_px = false;
	body_node_unlock();
}

static void
vent_to(uint8_t pct, const char *what)
{
	ESP_LOGI(ttag, "vent: %s (%u %%)", what, pct);
	body_node_lock();
	body_node.test_vent = true;
	body_node.vent_ddeg = body_vent_ddeg(pct, CONFIG_BODY_VENT_CLOSED_DDEG,
	    CONFIG_BODY_VENT_OPEN_DDEG);
	body_node_unlock();
	pause_ms(1500);
}

static void
test_vent(void)
{
	vent_to(0, "shut");
	vent_to(100, "open");
	vent_to(0, "shut");
	body_node_lock();
	body_node.test_vent = false;
	body_node_unlock();
}

static void
needle_to(unsigned kmh, uint32_t ms)
{
	ESP_LOGI(ttag, "needle: %u km/h", kmh);
	body_node_lock();
	body_node.test_needle = true;
	body_node.needle_steps = body_needle_steps((uint16_t)(kmh * 10),
	    STEPS_FULL);
	body_node_unlock();
	pause_ms(ms);
}

static void
test_needle(void)
{
	needle_to(0, 1000);
	needle_to(120, 2000);
	needle_to(60, 1500);
	needle_to(0, 2000);
	body_node_lock();
	body_node.test_needle = false;
	body_node_unlock();
}

static void
selftest_task(void *arg)
{
	enum part p = (enum part)(intptr_t)arg;

	ESP_LOGI(ttag, "self-test %s: start", part_names[p]);
	if (p == PART_ALL || p == PART_LED)
		test_led();
	if (p == PART_ALL || p == PART_PX)
		test_px();
	if (p == PART_ALL || p == PART_VENT)
		test_vent();
	if (p == PART_ALL || p == PART_NEEDLE)
		test_needle();
	body_node_lock();
	body_node.test_px = false;
	body_node.test_vent = false;
	body_node.test_needle = false;
	body_node.test_led = false;
	body_node.test_running = false;
	body_node_unlock();
	ESP_LOGI(ttag, "self-test %s: done, outputs follow the frames again",
	    part_names[p]);
	vTaskDelete(NULL);
}

static int
part_find(const char *name)
{
	int i;

	for (i = 0; i < PART_N; i++)
		if (strcmp(name, part_names[i]) == 0)
			return (i);
	return (-1);
}

/*
 * Starts the self-test of one part ("all", "led", "px", "vent" or
 * "needle"). Called by the console and the status task. Returns false if
 * a self-test is already running or part is unknown.
 */
bool
body_selftest_start(const char *part)
{
	int p = part_find(part);

	if (p < 0)
		return (false);
	body_node_lock();
	if (body_node.test_running) {
		body_node_unlock();
		return (false);
	}
	body_node.test_running = true;
	body_node_unlock();
	if (xTaskCreate(selftest_task, "selftest", TEST_STACK,
		(void *)(intptr_t)p, TEST_PRIO, NULL) != pdPASS) {
		body_node_lock();
		body_node.test_running = false;
		body_node_unlock();
		return (false);
	}
	return (true);
}

static void
help(void)
{
	printf("commands:\n"
	       "  help                 this list\n"
	       "  status               state and counters\n"
	       "  test [PART]          self-test: all (default), led, px, "
	       "vent, needle\n"
	       "  light R G B BRIGHT   cabin light, 0-255 and 0-100\n"
	       "  hazard 0|1           hazard rings off or on\n"
	       "  vent PCT             vent opening, 0-100\n"
	       "  speed KMH            needle, 0-120\n"
	       "  home                 home the needle against its stop\n"
	       "The light, hazard, vent and speed commands act as frames "
	       "from the bus;\nthe next frame from the bus replaces them.\n");
}

/* Builds a LIGHT_CMD from the current light with the changes asked for. */
static void
cmd_light(int r, int g, int b, int bright, int hazard)
{
	struct gw_frame f;
	struct body_light l;

	body_node_lock();
	l = body_node.b.light;
	body_node_unlock();
	memset(&f, 0, sizeof(f));
	f.id = BODY_ID_LIGHT;
	f.len = BODY_LIGHT_LEN;
	f.data[BODY_LIGHT_R] = (uint8_t)(r >= 0 ? r : l.r);
	f.data[BODY_LIGHT_G] = (uint8_t)(g >= 0 ? g : l.g);
	f.data[BODY_LIGHT_B] = (uint8_t)(b >= 0 ? b : l.b);
	f.data[BODY_LIGHT_BRIGHT] = (uint8_t)(bright >= 0 ? bright : l.bright);
	f.data[BODY_LIGHT_HAZARD] = (uint8_t)(hazard >= 0 ? hazard : l.hazard);
	f.data[5] = local_counter++;
	if (body_node_rx(&f) != BODY_RX_LIGHT)
		printf("refused\n");
}

static void
cmd_vent(int pct)
{
	struct gw_frame f;

	memset(&f, 0, sizeof(f));
	f.id = BODY_ID_VENT;
	f.len = BODY_VENT_LEN;
	f.data[BODY_VENT_PCT] = (uint8_t)pct;
	f.data[1] = local_counter++;
	if (body_node_rx(&f) != BODY_RX_VENT)
		printf("refused\n");
}

static void
cmd_speed(int kmh)
{
	struct gw_frame f;
	uint16_t dkmh = (uint16_t)(kmh * 10);

	memset(&f, 0, sizeof(f));
	f.id = BODY_ID_SPEED;
	f.len = BODY_SPEED_LEN;
	f.flags = GW_F_FD | GW_F_BRS;
	f.data[0] = (uint8_t)(dkmh >> 8);
	f.data[1] = (uint8_t)dkmh;
	f.data[4] = local_counter++;
	if (body_node_rx(&f) != BODY_RX_SPEED)
		printf("refused\n");
}

static bool
in_range(int v, int lo, int hi)
{
	return (v >= lo && v <= hi);
}

static void
run(const char *line)
{
	char word[16], arg[16];
	int a, b, c, d, n;

	n = sscanf(line, "%15s %15s", word, arg);
	if (n < 1)
		return;
	if (strcmp(word, "help") == 0)
		help();
	else if (strcmp(word, "status") == 0)
		body_print_status();
	else if (strcmp(word, "test") == 0) {
		if (n < 2)
			strcpy(arg, "all");
		if (part_find(arg) < 0)
			printf("unknown part '%s'\n", arg);
		else if (!body_selftest_start(arg))
			printf("a self-test is already running\n");
	} else if (strcmp(word, "light") == 0) {
		if (sscanf(line, "%*s %d %d %d %d", &a, &b, &c, &d) == 4 &&
		    in_range(a, 0, 255) && in_range(b, 0, 255) &&
		    in_range(c, 0, 255) && in_range(d, 0, BODY_BRIGHT_MAX))
			cmd_light(a, b, c, d, -1);
		else
			printf("usage: light R G B BRIGHT\n");
	} else if (strcmp(word, "hazard") == 0) {
		if (sscanf(line, "%*s %d", &a) == 1 && in_range(a, 0, 1))
			cmd_light(-1, -1, -1, -1, a);
		else
			printf("usage: hazard 0|1\n");
	} else if (strcmp(word, "vent") == 0) {
		if (sscanf(line, "%*s %d", &a) == 1 &&
		    in_range(a, 0, BODY_VENT_MAX))
			cmd_vent(a);
		else
			printf("usage: vent PCT\n");
	} else if (strcmp(word, "speed") == 0) {
		if (sscanf(line, "%*s %d", &a) == 1 &&
		    in_range(a, 0, BODY_SPEED_MAX_KMH))
			cmd_speed(a);
		else
			printf("usage: speed KMH\n");
	} else if (strcmp(word, "home") == 0) {
		body_node_lock();
		body_node.home_req = true;
		body_node_unlock();
	} else
		printf("unknown command '%s'; try help\n", word);
}

static void
console_task(void *arg)
{
	char line[CONSOLE_LINE];
	size_t len = 0;
	int ch;

	(void)arg;
	for (;;) {
		ch = getchar();
		if (ch == EOF) {
			/* No host on the USB port: wait for one. */
			clearerr(stdin);
			vTaskDelay(pdMS_TO_TICKS(CONSOLE_RETRY_MS));
			continue;
		}
		if (ch == '\r' || ch == '\n') {
			if (len == 0)
				continue;
			line[len] = '\0';
			printf("> %s\n", line);
			run(line);
			len = 0;
		} else if (len < sizeof(line) - 1)
			line[len++] = (char)ch;
	}
}

/*
 * Installs the USB Serial/JTAG driver, so that reads from the console
 * block until a character comes and writes give up when no host reads,
 * and starts the console task. Called once from app_main().
 */
esp_err_t
body_console_start(void)
{
	usb_serial_jtag_driver_config_t cfg = {
		.rx_buffer_size = CONSOLE_BUF,
		.tx_buffer_size = CONSOLE_BUF,
	};
	esp_err_t err;

	err = usb_serial_jtag_driver_install(&cfg);
	if (err != ESP_OK)
		return (err);
	usb_serial_jtag_vfs_use_driver();
	setvbuf(stdin, NULL, _IONBF, 0);
	if (xTaskCreate(console_task, "console", CONSOLE_STACK, NULL,
		CONSOLE_PRIO, NULL) != pdPASS)
		return (ESP_ERR_NO_MEM);
	ESP_LOGI(tag,
	    "type 'help' on the USB console; 'test' runs the "
	    "self-test");
	return (ESP_OK);
}
