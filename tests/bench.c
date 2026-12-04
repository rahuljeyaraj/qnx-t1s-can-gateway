/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The fake two-bus bench; see bench.h for the script language.
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "conf.h"
#include "gw.h"
#include "gw_frame.h"
#include "route.h"
#include "t.h"

#ifndef DEMO_CONF
#error "DEMO_CONF names config/demo.conf.example; see tests/Makefile"
#endif

#define SENT_MAX	64
#define SCRIPT_LINE_MAX 512
#define TOK_MAX		80
#define MSG_MAX		512
/* Timer runs in one clock move before the bench calls it a hang. */
#define TICKS_MAX 100000

struct sent {
	uint64_t t;
	enum gw_bus bus;
	struct gw_frame f;
};

static struct bench {
	const char *name;
	unsigned line;
	bool failed;

	struct gw_conf conf;
	struct gw gw;
	uint64_t now;
	enum gw_state state[GW_BUS_N];

	unsigned nsent; /* routed frames not yet expected, oldest first */
	struct sent sent[SENT_MAX];
	unsigned nstatus[GW_BUS_N]; /* GW_STATUS since the last check */
	struct gw_frame status[GW_BUS_N];
} b;

static void
fail(const char *fmt, ...)
{
	char msg[MSG_MAX];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	t_check(b.name, (int)b.line, false, msg);
	b.failed = true;
}

/* Writes f as the script would: "fd brs 0x220 02 07". */
static const char *
fmt_frame(const struct gw_frame *f, char *buf, size_t size)
{
	static const struct {
		uint8_t flag;
		const char *name;
	} names[] = { { GW_F_EFF, "eff " }, { GW_F_RTR, "rtr " },
		{ GW_F_FD, "fd " }, { GW_F_BRS, "brs " },
		{ GW_F_ESI, "esi " } };
	size_t n = 0, i;

	buf[0] = '\0';
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if ((f->flags & names[i].flag) != 0)
			n += (size_t)snprintf(buf + n, size - n, "%s",
			    names[i].name);
	n += (size_t)snprintf(buf + n, size - n, "0x%lx", (unsigned long)f->id);
	for (i = 0; i < f->len && n < size; i++)
		n += (size_t)snprintf(buf + n, size - n, " %02x", f->data[i]);
	return (buf);
}

static int
bench_send(void *arg, enum gw_bus bus, const struct gw_frame *f)
{
	char buf[MSG_MAX];

	(void)arg;
	if (b.state[bus] == GW_STATE_DOWN)
		fail("sent on %s, which is down: %s", conf_bus_name(bus),
		    fmt_frame(f, buf, sizeof(buf)));
	if (f->id == GW_STATUS_ID && (f->flags & GW_F_EFF) == 0) {
		b.nstatus[bus]++;
		b.status[bus] = *f;
		return (0);
	}
	if (b.nsent == SENT_MAX) {
		fail("more than %d frames waiting to be expected", SENT_MAX);
		return (0);
	}
	b.sent[b.nsent].t = b.now;
	b.sent[b.nsent].bus = bus;
	b.sent[b.nsent].f = *f;
	b.nsent++;
	return (0);
}

static uint64_t
bench_now(void *arg)
{
	(void)arg;
	return (b.now);
}

static void
bench_log(void *arg, enum gw_log level, const char *msg)
{
	(void)arg;
	(void)level;
	(void)msg;
}

static const struct gw_env env = { bench_send, bench_now, bench_log, NULL };

/* Moves the clock to t, running each timer when it falls due. */
static void
advance_to(uint64_t t)
{
	uint64_t d;
	unsigned n;

	if (t < b.now) {
		fail("time %lu is before now (%lu)", (unsigned long)t,
		    (unsigned long)b.now);
		return;
	}
	for (n = 0; n < TICKS_MAX; n++) {
		d = gw_next_deadline_ms(&b.gw);
		if (d > t) {
			b.now = t;
			return;
		}
		if (d > b.now)
			b.now = d;
		gw_tick(&b.gw);
	}
	fail("the timers do not move past %lu", (unsigned long)b.now);
}

static bool
parse_ul(const char *s, unsigned long *v)
{
	char *end;

	if (s[0] < '0' || s[0] > '9')
		return (false);
	*v = strtoul(s, &end, 0);
	return (*end == '\0');
}

static bool
parse_byte(const char *s, uint8_t *v)
{
	char *end;

	if (strlen(s) != 2)
		return (false);
	*v = (uint8_t)strtoul(s, &end, 16);
	return (*end == '\0');
}

static bool
parse_bus(const char *s, enum gw_bus *bus)
{
	int i;

	for (i = 0; i < GW_BUS_N; i++) {
		if (strcmp(s, conf_bus_name((enum gw_bus)i)) == 0) {
			*bus = (enum gw_bus)i;
			return (true);
		}
	}
	fail("'%s' is not a bus", s);
	return (false);
}

/* Parses "[flags] <id> [bytes]" from n words. */
static bool
parse_frame(int n, char **w, struct gw_frame *f, bool *self)
{
	static const struct {
		const char *name;
		uint8_t flag;
	} flags[] = { { "eff", GW_F_EFF }, { "rtr", GW_F_RTR },
		{ "fd", GW_F_FD }, { "brs", GW_F_BRS }, { "esi", GW_F_ESI } };
	unsigned long id;
	size_t j;
	int i = 0;

	memset(f, 0, sizeof(*f));
	*self = false;
	for (; i < n; i++) {
		if (strcmp(w[i], "self") == 0) {
			*self = true;
			continue;
		}
		for (j = 0; j < sizeof(flags) / sizeof(flags[0]); j++)
			if (strcmp(w[i], flags[j].name) == 0)
				break;
		if (j == sizeof(flags) / sizeof(flags[0]))
			break;
		f->flags |= flags[j].flag;
	}
	if (i == n || !parse_ul(w[i], &id) || id > GW_EFF_MASK) {
		fail("missing or bad id");
		return (false);
	}
	f->id = (uint32_t)id;
	for (i++; i < n; i++) {
		if (f->len == GW_MAX_DATA ||
		    !parse_byte(w[i], &f->data[f->len])) {
			fail("'%s' is not a byte (two hex digits)", w[i]);
			return (false);
		}
		f->len++;
	}
	return (true);
}

static bool
same_frame(const struct gw_frame *a, const struct gw_frame *c)
{
	return (a->id == c->id && a->flags == c->flags && a->len == c->len &&
	    memcmp(a->data, c->data, a->len) == 0);
}

static void
cmd_expect(int n, char **w)
{
	char got[MSG_MAX], want[MSG_MAX];
	struct gw_frame f;
	enum gw_bus bus;
	unsigned i;
	bool self;

	if (n < 2 || !parse_bus(w[0], &bus) ||
	    !parse_frame(n - 1, w + 1, &f, &self))
		return;
	fmt_frame(&f, want, sizeof(want));
	for (i = 0; i < b.nsent; i++)
		if (b.sent[i].bus == bus)
			break;
	if (i == b.nsent) {
		fail("expected on %s: %s; nothing was sent", w[0], want);
		return;
	}
	fmt_frame(&b.sent[i].f, got, sizeof(got));
	if (!same_frame(&b.sent[i].f, &f))
		fail("expected on %s: %s; got %s", w[0], want, got);
	else if (b.sent[i].t != b.now)
		fail("expected on %s at %lu: %s; it went at %lu", w[0],
		    (unsigned long)b.now, want, (unsigned long)b.sent[i].t);
	b.nsent--;
	memmove(&b.sent[i], &b.sent[i + 1], (b.nsent - i) * sizeof(b.sent[0]));
}

static void
cmd_none(void)
{
	char buf[MSG_MAX];
	unsigned i;

	for (i = 0; i < b.nsent; i++)
		fail("not expected: at %lu on %s: %s",
		    (unsigned long)b.sent[i].t, conf_bus_name(b.sent[i].bus),
		    fmt_frame(&b.sent[i].f, buf, sizeof(buf)));
	b.nsent = 0;
}

static void
cmd_status(int n, char **w, bool want_status)
{
	enum gw_bus bus;
	uint8_t b0 = 0;

	if (n != (want_status ? 2 : 1) || !parse_bus(w[0], &bus)) {
		fail("status needs a bus and byte 0; nostatus a bus");
		return;
	}
	if (want_status && !parse_byte(w[1], &b0)) {
		fail("'%s' is not a byte (two hex digits)", w[1]);
		return;
	}
	if (!want_status && b.nstatus[bus] != 0)
		fail("%u GW_STATUS frames went out on %s", b.nstatus[bus],
		    w[0]);
	else if (want_status && b.nstatus[bus] == 0)
		fail("no GW_STATUS went out on %s", w[0]);
	else if (want_status && b.status[bus].data[0] != b0)
		fail("GW_STATUS on %s: byte 0 is %02x, not %02x", w[0],
		    b.status[bus].data[0], b0);
	b.nstatus[bus] = 0;
}

static void
cmd_state(const char *cmd, int n, char **w)
{
	enum gw_state state;
	enum gw_bus bus;

	if (n != 1 || !parse_bus(w[0], &bus))
		return;
	if (strcmp(cmd, "down") == 0)
		state = GW_STATE_DOWN;
	else if (strcmp(cmd, "up") == 0)
		state = GW_STATE_UP;
	else
		state = GW_STATE_PASSIVE;
	b.state[bus] = state;
	gw_bus_state(&b.gw, bus, state);
}

#define BUS_STAT(x)   { #x, offsetof(struct gw_bus_stats, x) }
#define ROUTE_STAT(x) { #x, offsetof(struct gw_route_stats, x) }

/* The counters "count" knows, by name: all uint32_t. */
struct counter {
	const char *name;
	size_t off;
};

static const struct counter bus_stats[] = {
	BUS_STAT(rx),
	BUS_STAT(self),
	BUS_STAT(unrouted),
	BUS_STAT(tx),
	BUS_STAT(drop_down),
	BUS_STAT(drop_send),
};

static const struct counter route_stats[] = {
	ROUTE_STAT(in),
	ROUTE_STAT(out),
	ROUTE_STAT(held),
	ROUTE_STAT(replaced),
	ROUTE_STAT(drop_down),
	ROUTE_STAT(drop_len),
	ROUTE_STAT(drop_map),
	ROUTE_STAT(drop_send),
	ROUTE_STAT(timeouts),
};

static void
cmd_count(int n, char **w)
{
	const struct counter *c = NULL;
	const unsigned char *base = NULL;
	unsigned long want;
	uint32_t got;
	size_t i, nc = 0;
	int bus;

	if (n != 3 || !parse_ul(w[2], &want)) {
		fail("count needs a bus or route, a counter and a number");
		return;
	}
	for (bus = 0; bus < GW_BUS_N; bus++) {
		if (strcmp(w[0], conf_bus_name((enum gw_bus)bus)) == 0) {
			base = (const unsigned char *)&b.gw.st[bus];
			c = bus_stats;
			nc = sizeof(bus_stats) / sizeof(bus_stats[0]);
		}
	}
	for (i = 0; base == NULL && i < b.conf.nroutes; i++) {
		if (strcmp(w[0], b.conf.routes[i].name) == 0) {
			base = (const unsigned char *)&b.conf.routes[i].st;
			c = route_stats;
			nc = sizeof(route_stats) / sizeof(route_stats[0]);
		}
	}
	if (base == NULL) {
		fail("'%s' is not a bus or a route", w[0]);
		return;
	}
	for (i = 0; i < nc; i++) {
		if (strcmp(w[1], c[i].name) == 0) {
			memcpy(&got, base + c[i].off, sizeof(got));
			if (got != want)
				fail("%s %s is %lu, not %lu", w[0], w[1],
				    (unsigned long)got, want);
			return;
		}
	}
	fail("'%s' is not a counter of %s", w[1], w[0]);
}

static void
run_line(char *s)
{
	char *w[TOK_MAX];
	unsigned long t;
	struct gw_frame f;
	enum gw_bus bus;
	char *hash;
	bool self;
	int n = 0;

	hash = strchr(s, '#');
	if (hash != NULL)
		*hash = '\0';
	for (s = strtok(s, " \t"); s != NULL; s = strtok(NULL, " \t")) {
		if (n == TOK_MAX) {
			fail("too many words");
			return;
		}
		w[n++] = s;
	}
	if (n == 0)
		return;

	if (strcmp(w[0], "at") == 0 || strcmp(w[0], "advance") == 0) {
		if (n < 2 || !parse_ul(w[1], &t)) {
			fail("%s needs a time in ms", w[0]);
			return;
		}
		advance_to(strcmp(w[0], "at") == 0 ? t : b.now + t);
		if (b.failed || n == 2)
			return;
		memmove(w, w + 2, (size_t)(n - 2) * sizeof(w[0]));
		n -= 2;
	}

	if (strcmp(w[0], "expect") == 0)
		cmd_expect(n - 1, w + 1);
	else if (strcmp(w[0], "none") == 0 && n == 1)
		cmd_none();
	else if (strcmp(w[0], "status") == 0)
		cmd_status(n - 1, w + 1, true);
	else if (strcmp(w[0], "nostatus") == 0)
		cmd_status(n - 1, w + 1, false);
	else if (strcmp(w[0], "down") == 0 || strcmp(w[0], "up") == 0 ||
	    strcmp(w[0], "passive") == 0)
		cmd_state(w[0], n - 1, w + 1);
	else if (strcmp(w[0], "count") == 0)
		cmd_count(n - 1, w + 1);
	else if (parse_bus(w[0], &bus) && parse_frame(n - 1, w + 1, &f, &self))
		gw_input(&b.gw, bus, &f, self);
}

static void
conf_msg(void *arg, enum gw_log level, const char *msg)
{
	(void)arg;
	if (level == GW_LOG_ERROR)
		t_diag("%s", msg);
}

/* Runs script under the file at path, or else the configuration text conf. */
static bool
run(const char *name, const char *path, const char *conf, const char *script)
{
	char line[SCRIPT_LINE_MAX];
	const char *nl;
	size_t len;
	int bus, error;

	memset(&b, 0, sizeof(b));
	b.name = name;
	if (path != NULL)
		error = conf_load(&b.conf, path, conf_msg, NULL);
	else
		error = conf_parse(&b.conf, conf, strlen(conf), name, conf_msg,
		    NULL);
	if (error != 0) {
		fail("configuration error %d", error);
		return (false);
	}
	gw_init(&b.gw, &b.conf, &env);
	for (bus = 0; bus < GW_BUS_N; bus++) {
		b.state[bus] = GW_STATE_UP;
		gw_bus_state(&b.gw, (enum gw_bus)bus, GW_STATE_UP);
	}

	while (*script != '\0' && !b.failed) {
		b.line++;
		nl = strchr(script, '\n');
		len = nl != NULL ? (size_t)(nl - script) : strlen(script);
		if (len >= sizeof(line)) {
			fail("line too long");
			break;
		}
		memcpy(line, script, len);
		line[len] = '\0';
		run_line(line);
		script += nl != NULL ? len + 1 : len;
	}
	if (!b.failed)
		cmd_none();
	return (!b.failed);
}

bool
bench_run(const char *name, const char *conf, const char *script)
{
	return (run(name, conf == NULL ? DEMO_CONF : NULL, conf, script));
}

bool
bench_run_file(const char *name, const char *path, const char *script)
{
	return (run(name, path, NULL, script));
}
