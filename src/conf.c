/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The configuration file parser. See conf.h for the file format and
 * docs/usage.md for the keys.
 *
 * Portable C99: standard headers only.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "acf.h"
#include "conf.h"
#include "gw_frame.h"
#include "route.h"

/* The most words on one line: "timeout <ms>" and a 64-byte frame. */
#define TOK_MAX (2 + GW_MAX_DATA)
#define MSG_MAX 256

struct parser {
	struct gw_conf *conf;
	const char *name;
	conf_msg_cb_t *cb;
	void *arg;
	unsigned line;
	uint32_t seen;	    /* top-level keys given, by key index */
	unsigned mode_line; /* line of t1s_mode */
	struct gw_route *r; /* the open route block, or NULL */
	uint32_t r_seen;    /* route keys given in the open block */
	unsigned route_line[CONF_MAX_ROUTES];
};

static const char *const bus_names[GW_BUS_N] = {
	[GW_BUS_CAN] = "can",
	[GW_BUS_T1S] = "t1s",
	[GW_BUS_LOCAL] = "local",
};

static const char *const log_names[] = {
	[GW_LOG_ERROR] = "error",
	[GW_LOG_WARN] = "warn",
	[GW_LOG_INFO] = "info",
	[GW_LOG_DEBUG] = "debug",
};

/* Returns the configuration name of a bus, such as "can". */
const char *
conf_bus_name(enum gw_bus bus)
{
	if ((unsigned)bus >= GW_BUS_N)
		return ("?");
	return (bus_names[bus]);
}

static void
report(struct parser *p, enum gw_log level, unsigned line, const char *fmt,
    va_list ap)
{
	char msg[MSG_MAX];
	int n;

	if (p->cb == NULL)
		return;
	/* Line 0 stands for the file as a whole. */
	if (line != 0)
		n = snprintf(msg, sizeof(msg), "%s:%u: %s", p->name, line,
		    level == GW_LOG_WARN ? "warning: " : "");
	else
		n = snprintf(msg, sizeof(msg), "%s: %s", p->name,
		    level == GW_LOG_WARN ? "warning: " : "");
	if (n > 0 && (size_t)n < sizeof(msg))
		vsnprintf(msg + n, sizeof(msg) - (size_t)n, fmt, ap);
	p->cb(p->arg, level, msg);
}

/* Reports an error at line and returns EINVAL. */
static int
err_at(struct parser *p, unsigned line, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	report(p, GW_LOG_ERROR, line, fmt, ap);
	va_end(ap);
	return (EINVAL);
}

static void
warn_at(struct parser *p, unsigned line, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	report(p, GW_LOG_WARN, line, fmt, ap);
	va_end(ap);
}

/* Parses a decimal or 0x-prefixed hexadecimal number without a sign. */
static bool
parse_u32(const char *s, uint32_t *out)
{
	uint32_t v = 0, base = 10, d;

	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		base = 16;
		s += 2;
	}
	if (*s == '\0')
		return (false);
	for (; *s != '\0'; s++) {
		if (*s >= '0' && *s <= '9')
			d = (uint32_t)(*s - '0');
		else if (base == 16 && *s >= 'a' && *s <= 'f')
			d = (uint32_t)(*s - 'a' + 10);
		else if (base == 16 && *s >= 'A' && *s <= 'F')
			d = (uint32_t)(*s - 'A' + 10);
		else
			return (false);
		if (v > (UINT32_MAX - d) / base)
			return (false);
		v = v * base + d;
	}
	*out = v;
	return (true);
}

/* Parses a number for "what" and checks that it is in min..max. */
static int
num(struct parser *p, const char *s, const char *what, uint32_t min,
    uint32_t max, uint32_t *out)
{
	if (!parse_u32(s, out))
		return (
		    err_at(p, p->line, "%s: '%s' is not a number", what, s));
	if (*out < min || *out > max)
		return (
		    err_at(p, p->line, "%s: %s is out of range (%lu to %lu)",
			what, s, (unsigned long)min, (unsigned long)max));
	return (0);
}

static int
hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return (c - '0');
	if (c >= 'a' && c <= 'f')
		return (c - 'a' + 10);
	if (c >= 'A' && c <= 'F')
		return (c - 'A' + 10);
	return (-1);
}

/* Parses exactly two hexadecimal digits, such as "0a". */
static bool
parse_hex_byte(const char *s, uint8_t *out)
{
	int hi, lo;

	if (s[0] == '\0' || s[1] == '\0' || s[2] != '\0')
		return (false);
	hi = hex_digit(s[0]);
	lo = hex_digit(s[1]);
	if (hi < 0 || lo < 0)
		return (false);
	*out = (uint8_t)(hi << 4 | lo);
	return (true);
}

/* Parses a MAC address written as six two-digit groups, "02:00:...". */
static bool
parse_mac(const char *s, uint8_t mac[CONF_MAC_LEN])
{
	char byte[3];
	unsigned i;

	for (i = 0; i < CONF_MAC_LEN; i++) {
		if (s[0] == '\0' || s[1] == '\0')
			return (false);
		byte[0] = s[0];
		byte[1] = s[1];
		byte[2] = '\0';
		if (!parse_hex_byte(byte, &mac[i]))
			return (false);
		s += 2;
		if (i < CONF_MAC_LEN - 1 && *s++ != ':')
			return (false);
	}
	return (*s == '\0');
}

/* Parses a dotted-decimal IPv4 address, "192.0.2.1". */
static bool
parse_ipv4(const char *s, uint8_t addr[4])
{
	uint32_t v;
	unsigned i, digits;

	for (i = 0; i < 4; i++) {
		v = 0;
		for (digits = 0; *s >= '0' && *s <= '9'; digits++, s++) {
			v = v * 10 + (uint32_t)(*s - '0');
			if (digits == 3 || v > 255)
				return (false);
		}
		if (digits == 0)
			return (false);
		addr[i] = (uint8_t)v;
		if (i < 3 && *s++ != '.')
			return (false);
	}
	return (*s == '\0');
}

/* Returns the bus named s, or GW_BUS_N if there is none. */
static enum gw_bus
parse_bus(const char *s)
{
	int bus;

	for (bus = 0; bus < GW_BUS_N; bus++)
		if (strcmp(s, bus_names[bus]) == 0)
			return ((enum gw_bus)bus);
	return (GW_BUS_N);
}

/* Each key handler gets the words after the key. */
static int
one_value(struct parser *p, const char *key, int n)
{
	if (n != 1)
		return (err_at(p, p->line, "%s needs one value", key));
	return (0);
}

static int
set_ifname(struct parser *p, const char *key, int n, char **v, char *dst)
{
	if (one_value(p, key, n) != 0)
		return (EINVAL);
	if (strlen(v[0]) >= CONF_IFNAME_MAX)
		return (err_at(p, p->line,
		    "%s: interface name '%s' is too long (limit %d characters)",
		    key, v[0], CONF_IFNAME_MAX - 1));
	strcpy(dst, v[0]);
	return (0);
}

/* A path, or "" for none when may_be_empty. */
static int
set_path(struct parser *p, const char *key, int n, char **v, char *dst,
    bool may_be_empty)
{
	const char *s;

	if (one_value(p, key, n) != 0)
		return (EINVAL);
	s = v[0];
	if (may_be_empty && strcmp(s, "\"\"") == 0)
		s = "";
	if (strlen(s) >= CONF_PATH_MAX)
		return (err_at(p, p->line,
		    "%s: path is too long (limit %d characters)", key,
		    CONF_PATH_MAX - 1));
	if (s[0] != '/' && !(may_be_empty && s[0] == '\0'))
		return (err_at(p, p->line, "%s: '%s' is not an absolute path",
		    key, v[0]));
	strcpy(dst, s);
	return (0);
}

static int
key_can(struct parser *p, int n, char **v)
{
	return (set_ifname(p, "can", n, v, p->conf->can_if));
}

static int
key_can_sock(struct parser *p, int n, char **v)
{
	return (set_path(p, "can_sock", n, v, p->conf->can_sock, true));
}

static int
key_t1s(struct parser *p, int n, char **v)
{
	return (set_ifname(p, "t1s", n, v, p->conf->t1s_if));
}

static int
key_t1s_mode(struct parser *p, int n, char **v)
{
	if (one_value(p, "t1s_mode", n) != 0)
		return (EINVAL);
	if (strcmp(v[0], "l2") == 0)
		p->conf->t1s_mode = CONF_T1S_L2;
	else if (strcmp(v[0], "udp") == 0)
		p->conf->t1s_mode = CONF_T1S_UDP;
	else
		return (err_at(p, p->line, "t1s_mode: '%s' is not l2 or udp",
		    v[0]));
	p->mode_line = p->line;
	return (0);
}

static int
key_t1s_bpf(struct parser *p, int n, char **v)
{
	return (set_path(p, "t1s_bpf", n, v, p->conf->t1s_bpf, false));
}

static int
key_t1s_dst(struct parser *p, int n, char **v)
{
	if (one_value(p, "t1s_dst", n) != 0)
		return (EINVAL);
	if (!parse_mac(v[0], p->conf->t1s_dst))
		return (err_at(p, p->line,
		    "t1s_dst: '%s' is not a MAC address "
		    "(such as 02:00:00:00:00:01)",
		    v[0]));
	return (0);
}

static int
key_t1s_peer(struct parser *p, int n, char **v)
{
	if (one_value(p, "t1s_peer", n) != 0)
		return (EINVAL);
	if (!parse_ipv4(v[0], p->conf->t1s_peer))
		return (err_at(p, p->line,
		    "t1s_peer: '%s' is not an IPv4 address", v[0]));
	p->conf->has_t1s_peer = true;
	return (0);
}

static int
key_t1s_sock(struct parser *p, int n, char **v)
{
	return (set_path(p, "t1s_sock", n, v, p->conf->t1s_sock, true));
}

static int
key_bus_id(struct parser *p, int n, char **v)
{
	uint32_t x;

	if (one_value(p, "bus_id", n) != 0 ||
	    num(p, v[0], "bus_id", 0, ACF_CAN_BUS_ID_MASK, &x) != 0)
		return (EINVAL);
	p->conf->bus_id = (uint8_t)x;
	return (0);
}

static int
key_stream_index(struct parser *p, int n, char **v)
{
	uint32_t x;

	if (one_value(p, "stream_index", n) != 0 ||
	    num(p, v[0], "stream_index", 0, UINT16_MAX, &x) != 0)
		return (EINVAL);
	p->conf->stream_index = (uint16_t)x;
	return (0);
}

static int
key_local_port(struct parser *p, int n, char **v)
{
	uint32_t x;

	if (one_value(p, "local_port", n) != 0 ||
	    num(p, v[0], "local_port", 0, UINT16_MAX, &x) != 0)
		return (EINVAL);
	p->conf->local_port = (uint16_t)x;
	return (0);
}

/*
 * A name for name_attach(), or "" for none: letters, digits, ".", "_" and
 * "-", not starting with ".", so it is one plain path component.
 */
static int
key_app_channel(struct parser *p, int n, char **v)
{
	const char *s;
	size_t i;

	if (one_value(p, "app_channel", n) != 0)
		return (EINVAL);
	s = v[0];
	if (strcmp(s, "\"\"") == 0) {
		p->conf->app_channel[0] = '\0';
		return (0);
	}
	if (strlen(s) >= CONF_NAME_MAX)
		return (err_at(p, p->line,
		    "app_channel: name is too long (limit %d characters)",
		    CONF_NAME_MAX - 1));
	for (i = 0; s[i] != '\0'; i++) {
		if ((s[i] >= 'a' && s[i] <= 'z') ||
		    (s[i] >= 'A' && s[i] <= 'Z') ||
		    (s[i] >= '0' && s[i] <= '9') || s[i] == '_' ||
		    s[i] == '-' || (s[i] == '.' && i != 0))
			continue;
		return (err_at(p, p->line,
		    "app_channel: '%s' is not a name (letters, digits, '.', "
		    "'_' and '-', not starting with '.')",
		    s));
	}
	strcpy(p->conf->app_channel, s);
	return (0);
}

static int
key_status_interval(struct parser *p, int n, char **v)
{
	if (one_value(p, "status_interval", n) != 0)
		return (EINVAL);
	return (num(p, v[0], "status_interval", 0, UINT32_MAX,
	    &p->conf->status_interval_ms));
}

static int
key_reopen(struct parser *p, int n, char **v)
{
	if (one_value(p, "reopen", n) != 0)
		return (EINVAL);
	return (num(p, v[0], "reopen", 1, UINT32_MAX, &p->conf->reopen_ms));
}

static int
key_log(struct parser *p, int n, char **v)
{
	unsigned i;

	if (one_value(p, "log", n) != 0)
		return (EINVAL);
	for (i = 0; i < sizeof(log_names) / sizeof(log_names[0]); i++) {
		if (strcmp(v[0], log_names[i]) == 0) {
			p->conf->log_level = (enum gw_log)i;
			return (0);
		}
	}
	return (err_at(p, p->line,
	    "log: '%s' is not error, warn, info or debug", v[0]));
}

/* from <can|t1s> <id>[/<mask>] [eff] */
static int
key_from(struct parser *p, int n, char **v)
{
	struct gw_route *r = p->r;
	uint32_t limit;
	char *slash;

	if (n < 2 || n > 3)
		return (err_at(p, p->line,
		    "from needs a bus and an id[/mask], then optionally eff"));
	r->from = parse_bus(v[0]);
	if (r->from == GW_BUS_LOCAL)
		return (
		    err_at(p, p->line, "from: frames never come in on local"));
	if (r->from == GW_BUS_N)
		return (
		    err_at(p, p->line, "from: '%s' is not can or t1s", v[0]));
	r->eff = false;
	if (n == 3) {
		if (strcmp(v[2], "eff") != 0)
			return (
			    err_at(p, p->line, "from: '%s' is not eff", v[2]));
		r->eff = true;
	}
	limit = r->eff ? GW_EFF_MASK : GW_SFF_MASK;
	r->mask = limit;
	slash = strchr(v[1], '/');
	if (slash != NULL) {
		*slash = '\0';
		if (num(p, slash + 1, "from: mask", 0, limit, &r->mask) != 0)
			return (EINVAL);
	}
	if (num(p, v[1], "from: id", 0, limit, &r->match_id) != 0)
		return (EINVAL);
	if ((r->match_id & ~r->mask) != 0)
		return (err_at(p, p->line,
		    "from: id 0x%lx has bits outside the mask 0x%lx, so it "
		    "never matches",
		    (unsigned long)r->match_id, (unsigned long)r->mask));
	return (0);
}

/* to <bus>... */
static int
key_to(struct parser *p, int n, char **v)
{
	enum gw_bus bus;
	int i;

	if (n < 1)
		return (err_at(p, p->line, "to needs at least one bus"));
	for (i = 0; i < n; i++) {
		bus = parse_bus(v[i]);
		if (bus == GW_BUS_N)
			return (err_at(p, p->line,
			    "to: '%s' is not can, t1s or local", v[i]));
		if ((p->r->to & ROUTE_TO(bus)) != 0)
			return (
			    err_at(p, p->line, "to: %s is listed twice", v[i]));
		p->r->to |= ROUTE_TO(bus);
	}
	return (0);
}

static int
key_id(struct parser *p, int n, char **v)
{
	uint32_t x;

	if (one_value(p, "id", n) != 0 ||
	    num(p, v[0], "id", 0, GW_EFF_MASK, &x) != 0)
		return (EINVAL);
	p->r->out_id = x;
	return (0);
}

static int
key_fd(struct parser *p, int n, char **v)
{
	uint32_t x;

	if (one_value(p, "fd", n) != 0 || num(p, v[0], "fd", 0, 1, &x) != 0)
		return (EINVAL);
	p->r->out_fd = (int)x;
	return (0);
}

static int
key_brs(struct parser *p, int n, char **v)
{
	uint32_t x;

	if (one_value(p, "brs", n) != 0 || num(p, v[0], "brs", 0, 1, &x) != 0)
		return (EINVAL);
	p->r->out_brs = (int)x;
	return (0);
}

/* map <byte> <from>:<to>... */
static int
key_map(struct parser *p, int n, char **v)
{
	struct gw_route *r = p->r;
	uint32_t x, from, to;
	char *colon;
	int i, j;

	if (n < 2)
		return (err_at(p, p->line,
		    "map needs a byte index and at least one from:to pair"));
	if (n - 1 > ROUTE_MAP_MAX)
		return (err_at(p, p->line, "map: too many pairs (limit %d)",
		    ROUTE_MAP_MAX));
	if (num(p, v[0], "map: byte", 0, GW_MAX_DATA - 1, &x) != 0)
		return (EINVAL);
	r->map_byte = (uint8_t)x;
	for (i = 1; i < n; i++) {
		colon = strchr(v[i], ':');
		if (colon == NULL)
			return (err_at(p, p->line,
			    "map: '%s' is not a from:to pair", v[i]));
		*colon = '\0';
		if (num(p, v[i], "map: from", 0, UINT8_MAX, &from) != 0 ||
		    num(p, colon + 1, "map: to", 0, UINT8_MAX, &to) != 0)
			return (EINVAL);
		for (j = 0; j < r->map_n; j++)
			if (r->map_from[j] == from)
				return (err_at(p, p->line,
				    "map: %s is mapped twice", v[i]));
		r->map_from[r->map_n] = (uint8_t)from;
		r->map_to[r->map_n] = (uint8_t)to;
		r->map_n++;
	}
	return (0);
}

static int
key_min_interval(struct parser *p, int n, char **v)
{
	if (one_value(p, "min_interval", n) != 0)
		return (EINVAL);
	return (num(p, v[0], "min_interval", 0, UINT32_MAX,
	    &p->r->min_interval_ms));
}

/* timeout <ms> [<hex byte>...] */
static int
key_timeout(struct parser *p, int n, char **v)
{
	struct gw_frame *f = &p->r->timeout_frame;
	int i;

	if (n < 1)
		return (err_at(p, p->line,
		    "timeout needs a time in ms, then the frame's bytes"));
	if (num(p, v[0], "timeout", 1, UINT32_MAX, &p->r->timeout_ms) != 0)
		return (EINVAL);
	/* TOK_MAX keeps n - 1 at or below GW_MAX_DATA. */
	if (!acf_fd_len_ok((uint8_t)(n - 1)))
		return (err_at(p, p->line,
		    "timeout: %d bytes is not a CAN FD length "
		    "(0 to 8, 12, 16, 20, 24, 32, 48 or 64)",
		    n - 1));
	for (i = 1; i < n; i++)
		if (!parse_hex_byte(v[i], &f->data[i - 1]))
			return (err_at(p, p->line,
			    "timeout: '%s' is not a byte (two hex digits)",
			    v[i]));
	f->len = (uint8_t)(n - 1);
	return (0);
}

static const struct key {
	const char *name;
	int (*fn)(struct parser *, int, char **);
	bool in_route;
} keys[] = {
	{ "can", key_can, false },
	{ "can_sock", key_can_sock, false },
	{ "t1s", key_t1s, false },
	{ "t1s_mode", key_t1s_mode, false },
	{ "t1s_bpf", key_t1s_bpf, false },
	{ "t1s_dst", key_t1s_dst, false },
	{ "t1s_peer", key_t1s_peer, false },
	{ "t1s_sock", key_t1s_sock, false },
	{ "bus_id", key_bus_id, false },
	{ "stream_index", key_stream_index, false },
	{ "local_port", key_local_port, false },
	{ "app_channel", key_app_channel, false },
	{ "status_interval", key_status_interval, false },
	{ "reopen", key_reopen, false },
	{ "log", key_log, false },
	{ "from", key_from, true },
	{ "to", key_to, true },
	{ "id", key_id, true },
	{ "fd", key_fd, true },
	{ "brs", key_brs, true },
	{ "map", key_map, true },
	{ "min_interval", key_min_interval, true },
	{ "timeout", key_timeout, true },
};
#define NKEYS	   (sizeof(keys) / sizeof(keys[0]))
#define KEY_BIT(k) ((uint32_t)1 << ((k) - keys))

static int
route_begin(struct parser *p, int n, char **v)
{
	struct gw_conf *c = p->conf;
	struct gw_route *r;
	unsigned i;

	if (p->r != NULL)
		return (err_at(p, p->line,
		    "route inside route %s (missing end?)", p->r->name));
	if (n != 1)
		return (err_at(p, p->line, "route needs a name"));
	if (strlen(v[0]) >= ROUTE_NAME_MAX)
		return (err_at(p, p->line,
		    "route name '%s' is too long (limit %d characters)", v[0],
		    ROUTE_NAME_MAX - 1));
	for (i = 0; i < c->nroutes; i++)
		if (strcmp(c->routes[i].name, v[0]) == 0)
			return (err_at(p, p->line,
			    "route %s is already defined on line %u", v[0],
			    p->route_line[i]));
	if (c->nroutes == CONF_MAX_ROUTES)
		return (err_at(p, p->line, "too many routes (limit %d)",
		    CONF_MAX_ROUTES));

	r = &c->routes[c->nroutes];
	memset(r, 0, sizeof(*r));
	strcpy(r->name, v[0]);
	r->from = GW_BUS_N;
	r->out_id = ROUTE_KEEP;
	r->out_fd = ROUTE_KEEP;
	r->out_brs = ROUTE_KEEP;
	p->route_line[c->nroutes] = p->line;
	p->r = r;
	p->r_seen = 0;
	return (0);
}

/* The checks that need the whole route block. */
static int
route_end(struct parser *p, int n)
{
	struct gw_route *r = p->r;
	struct gw_frame *tf;
	uint32_t limit;
	bool to_can;

	if (r == NULL)
		return (err_at(p, p->line, "end without route"));
	tf = &r->timeout_frame;
	if (n != 0)
		return (err_at(p, p->line, "end takes no value"));
	if (r->from == GW_BUS_N)
		return (err_at(p, p->line, "route %s needs from", r->name));
	if (r->to == 0)
		return (err_at(p, p->line, "route %s needs to", r->name));

	limit = r->eff ? GW_EFF_MASK : GW_SFF_MASK;
	/* key_id() already keeps the id within 29 bits. */
	if (r->out_id > (int64_t)limit)
		return (err_at(p, p->line,
		    "route %s: id 0x%lx does not fit an 11-bit identifier",
		    r->name, (unsigned long)r->out_id));

	to_can = (r->to & ROUTE_TO(GW_BUS_CAN)) != 0;
	if (!to_can && (r->out_fd != ROUTE_KEEP || r->out_brs != ROUTE_KEEP))
		return (err_at(p, p->line,
		    "route %s: fd and brs apply to frames sent on can, and "
		    "the route does not send to can",
		    r->name));
	if (r->out_fd == 0 && r->out_brs == 1)
		return (err_at(p, p->line,
		    "route %s: brs 1 needs CAN FD frames, but fd is 0",
		    r->name));

	if (r->timeout_ms != 0) {
		if (r->timeout_ms <= r->min_interval_ms)
			return (err_at(p, p->line,
			    "route %s: timeout must be longer than "
			    "min_interval",
			    r->name));
		/* The timeout frame goes out as the route's frames would. */
		if (r->out_id != ROUTE_KEEP)
			tf->id = (uint32_t)r->out_id;
		else if (r->mask == limit)
			tf->id = r->match_id;
		else
			return (err_at(p, p->line,
			    "route %s: the timeout frame needs a fixed id: "
			    "give id, or match one id",
			    r->name));
		tf->flags = r->eff ? GW_F_EFF : 0;
		if (tf->len > GW_MAX_DATA_CLASSIC)
			tf->flags |= GW_F_FD;
		if (tf->len > GW_MAX_DATA_CLASSIC && to_can && r->out_fd == 0)
			return (err_at(p, p->line,
			    "route %s: the timeout frame is longer than 8 "
			    "bytes, but fd is 0",
			    r->name));
	}

	if (to_can && r->out_fd == 0)
		warn_at(p, p->line,
		    "route %s: fd 0: CAN FD frames longer than 8 bytes will "
		    "be dropped",
		    r->name);

	p->conf->nroutes++;
	p->r = NULL;
	return (0);
}

/*
 * Splits a line into words at spaces and tabs, after cutting off a "#"
 * comment. Returns the number of words, or -1 if there are too many.
 */
static int
split(char *s, char **tok)
{
	char *hash;
	int n = 0;

	hash = strchr(s, '#');
	if (hash != NULL)
		*hash = '\0';
	for (;;) {
		while (*s == ' ' || *s == '\t' || *s == '\r')
			s++;
		if (*s == '\0')
			return (n);
		if (n == TOK_MAX)
			return (-1);
		tok[n++] = s;
		while (*s != '\0' && *s != ' ' && *s != '\t' && *s != '\r')
			s++;
		if (*s != '\0')
			*s++ = '\0';
	}
}

static int
parse_line(struct parser *p, const char *text, size_t len)
{
	char buf[CONF_LINE_MAX];
	char *tok[TOK_MAX];
	const struct key *k;
	uint32_t *seen;
	int n;

	if (len >= sizeof(buf))
		return (
		    err_at(p, p->line, "line is too long (limit %d characters)",
			CONF_LINE_MAX - 1));
	if (memchr(text, '\0', len) != NULL)
		return (err_at(p, p->line, "line holds a NUL byte"));
	memcpy(buf, text, len);
	buf[len] = '\0';

	n = split(buf, tok);
	if (n < 0)
		return (
		    err_at(p, p->line, "too many words (limit %d)", TOK_MAX));
	if (n == 0)
		return (0);
	if (strcmp(tok[0], "route") == 0)
		return (route_begin(p, n - 1, tok + 1));
	if (strcmp(tok[0], "end") == 0)
		return (route_end(p, n - 1));

	for (k = keys; k < keys + NKEYS; k++)
		if (strcmp(tok[0], k->name) == 0)
			break;
	if (k == keys + NKEYS)
		return (err_at(p, p->line, "unknown key '%s'", tok[0]));
	if (k->in_route && p->r == NULL)
		return (
		    err_at(p, p->line, "%s belongs in a route block", k->name));
	if (!k->in_route && p->r != NULL)
		return (err_at(p, p->line,
		    "%s does not belong in route %s (missing end?)", k->name,
		    p->r->name));
	seen = k->in_route ? &p->r_seen : &p->seen;
	if ((*seen & KEY_BIT(k)) != 0)
		return (err_at(p, p->line, "%s is given twice", k->name));
	*seen |= KEY_BIT(k);
	return (k->fn(p, n - 1, tok + 1));
}

/*
 * Checks that no route can send a frame back to the bus it came from and
 * have it routed again. A route may send to its own source bus only with
 * an identifier rewrite to an identifier that no route matches there.
 */
static int
check_loops(struct parser *p)
{
	struct gw_conf *c = p->conf;
	struct gw_route *r, *q;
	struct gw_frame f;
	unsigned i, j;

	for (i = 0; i < c->nroutes; i++) {
		r = &c->routes[i];
		if ((r->to & ROUTE_TO(r->from)) == 0)
			continue;
		if (r->out_id == ROUTE_KEEP)
			return (err_at(p, p->route_line[i],
			    "route %s sends to its own source bus %s, which "
			    "needs an id rewrite",
			    r->name, conf_bus_name(r->from)));
		memset(&f, 0, sizeof(f));
		f.id = (uint32_t)r->out_id;
		f.flags = r->eff ? GW_F_EFF : 0;
		for (j = 0; j < c->nroutes; j++) {
			q = &c->routes[j];
			if (route_match(q, r->from, &f))
				return (err_at(p, p->route_line[i],
				    "route %s sends id 0x%lx back to %s, "
				    "where route %s matches it",
				    r->name, (unsigned long)f.id,
				    conf_bus_name(r->from), q->name));
		}
	}
	return (0);
}

/* Fills conf with the values used for keys the file does not give. */
void
conf_defaults(struct gw_conf *conf)
{
	static const uint8_t dst[CONF_MAC_LEN] = { 0x91, 0xe0, 0xf0, 0x00, 0x01,
		0x00 };

	memset(conf, 0, sizeof(*conf));
	strcpy(conf->can_if, "can0");
	strcpy(conf->t1s_if, "lan865x0");
	conf->t1s_mode = CONF_T1S_L2;
	strcpy(conf->t1s_bpf, "/dev/bpf");
	memcpy(conf->t1s_dst, dst, sizeof(dst));
	conf->bus_id = 1;
	conf->stream_index = 1;
	conf->reopen_ms = 1000;
	conf->log_level = GW_LOG_INFO;
}

/*
 * Parses len bytes of configuration text into conf, starting from the
 * defaults. name is the file name used in messages. Errors and warnings
 * go to cb, which may be NULL.
 *
 * Returns 0, or EINVAL after reporting the first error; conf is then
 * incomplete and must not be used.
 */
int
conf_parse(struct gw_conf *conf, const char *text, size_t len, const char *name,
    conf_msg_cb_t *cb, void *arg)
{
	struct parser p;
	const char *nl;
	size_t pos = 0, n;
	int error;

	memset(&p, 0, sizeof(p));
	p.conf = conf;
	p.name = name;
	p.cb = cb;
	p.arg = arg;
	conf_defaults(conf);

	while (pos < len) {
		p.line++;
		nl = memchr(text + pos, '\n', len - pos);
		n = nl != NULL ? (size_t)(nl - (text + pos)) : len - pos;
		error = parse_line(&p, text + pos, n);
		if (error != 0)
			return (error);
		pos += n + 1;
	}

	if (p.r != NULL)
		return (err_at(&p, p.route_line[conf->nroutes],
		    "route %s has no end", p.r->name));
	error = check_loops(&p);
	if (error != 0)
		return (error);
	if (conf->t1s_mode == CONF_T1S_UDP && !conf->has_t1s_peer)
		return (err_at(&p, p.mode_line, "t1s_mode udp needs t1s_peer"));
	if (conf->nroutes == 0)
		warn_at(&p, 0, "no routes: no frames will be forwarded");
	return (0);
}

/*
 * Reads and parses the configuration file at path; see conf_parse().
 * Returns 0, EINVAL for an error in the file, EFBIG for a file over
 * CONF_FILE_MAX bytes, or the errno of a failed read.
 */
int
conf_load(struct gw_conf *conf, const char *path, conf_msg_cb_t *cb, void *arg)
{
	char msg[MSG_MAX];
	char *text;
	FILE *fp;
	size_t len;
	int error;

	text = malloc(CONF_FILE_MAX + 1);
	if (text == NULL) {
		error = ENOMEM;
		goto out_report;
	}
	fp = fopen(path, "rb");
	if (fp == NULL) {
		error = errno != 0 ? errno : EIO;
		goto out_free;
	}
	/* C99 does not promise that a failed read sets errno; POSIX does. */
	errno = 0;
	len = fread(text, 1, CONF_FILE_MAX + 1, fp);
	error = ferror(fp) ? (errno != 0 ? errno : EIO) : 0;
	fclose(fp);
	if (error != 0)
		goto out_free;
	if (len > CONF_FILE_MAX) {
		if (cb != NULL) {
			snprintf(msg, sizeof(msg),
			    "%s: file is too large (limit %d bytes)", path,
			    CONF_FILE_MAX);
			cb(arg, GW_LOG_ERROR, msg);
		}
		free(text);
		return (EFBIG);
	}
	error = conf_parse(conf, text, len, path, cb, arg);
	free(text);
	return (error);

out_free:
	free(text);
out_report:
	if (cb != NULL) {
		snprintf(msg, sizeof(msg), "%s: %s", path, strerror(error));
		cb(arg, GW_LOG_ERROR, msg);
	}
	return (error);
}
