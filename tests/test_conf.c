/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the configuration parser in conf.c: the defaults, a file that
 * sets every key, the demo file, every error with its "file:line:"
 * message, the warnings, and reading files.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "conf.h"
#include "gw_frame.h"
#include "route.h"
#include "t.h"

#ifndef DEMO_CONF
#error "DEMO_CONF names config/demo.conf.example; see tests/Makefile"
#endif
#ifndef LAYERS_CONF
#error "LAYERS_CONF names config/layers.conf.example; see tests/Makefile"
#endif
#ifndef T_BUILD_DIR
#error "T_BUILD_DIR names the build directory; see tests/Makefile"
#endif

#define NAME "t.conf"

/* The messages the parser reported. */
struct msgs {
	unsigned errors, warnings;
	char last[512];
};

static void
collect(void *arg, enum gw_log level, const char *msg)
{
	struct msgs *m = arg;

	if (level == GW_LOG_ERROR)
		m->errors++;
	else
		m->warnings++;
	snprintf(m->last, sizeof(m->last), "%s", msg);
}

static struct gw_conf conf;

static int
parse(const char *text, struct msgs *m)
{
	memset(m, 0, sizeof(*m));
	return (conf_parse(&conf, text, strlen(text), NAME, collect, m));
}

static bool
t_eq_str(const char *got, const char *want)
{
	if (T_ASSERT(strcmp(got, want) == 0))
		return (true);
	t_diag("got  \"%s\"", got);
	t_diag("want \"%s\"", want);
	return (false);
}

/* text fails with exactly one error, msg. */
static void
check_error(const char *text, const char *msg)
{
	struct msgs m;
	int error;

	error = parse(text, &m);
	if (!T_EQ_U32(error, EINVAL) || !T_EQ_U32(m.errors, 1) ||
	    !t_eq_str(m.last, msg))
		t_diag("input: \"%s\"", text);
}

static void
test_defaults(void)
{
	static const uint8_t dst[6] = { 0x91, 0xe0, 0xf0, 0x00, 0x01, 0x00 };
	struct msgs m;

	T_EQ_U32(parse("", &m), 0);
	T_ASSERT(strcmp(conf.can_if, "can0") == 0);
	T_ASSERT(strcmp(conf.can_sock, "") == 0);
	T_ASSERT(strcmp(conf.t1s_if, "lan865x0") == 0);
	T_EQ_U32(conf.t1s_mode, CONF_T1S_L2);
	T_ASSERT(strcmp(conf.t1s_bpf, "/dev/bpf") == 0);
	T_EQ_BYTES(conf.t1s_dst, dst, 6);
	T_ASSERT(!conf.has_t1s_peer);
	T_ASSERT(strcmp(conf.t1s_sock, "") == 0);
	T_EQ_U32(conf.bus_id, 1);
	T_EQ_U32(conf.stream_index, 1);
	T_EQ_U32(conf.local_port, 0);
	T_ASSERT(strcmp(conf.app_channel, "") == 0);
	T_EQ_U32(conf.status_interval_ms, 0);
	T_EQ_U32(conf.reopen_ms, 1000);
	T_EQ_U32(conf.log_level, GW_LOG_INFO);
	T_EQ_U32(conf.nroutes, 0);
	/* An empty file is valid but routes nothing. */
	T_EQ_U32(m.errors, 0);
	T_EQ_U32(m.warnings, 1);
	t_eq_str(m.last,
	    NAME ": warning: no routes: no frames will be "
		 "forwarded");
}

/* Every key, with comments, tabs, CRLF line ends and both number forms. */
static void
test_every_key(void)
{
	static const char text[] =
	    "# a comment\r\n"
	    "\r\n"
	    "can\tcan1   # trailing comment\r\n"
	    "can_sock \"\"\n"
	    "t1s lan865x1\n"
	    "t1s_mode udp\n"
	    "t1s_bpf /alt/dev/bpf\n"
	    "t1s_dst 02:00:00:00:00:0A\n"
	    "t1s_peer 192.0.2.255\n"
	    "t1s_sock /alt\n"
	    "bus_id 0x1f\n"
	    "stream_index 0XfFfF\n"
	    "local_port 17221\n"
	    "app_channel t1s-gateway\n"
	    "status_interval 0x64\n"
	    "reopen 250\n"
	    "log debug\n"
	    "route diag\n"
	    "  from can 0x18daf100/0x1fffff00 eff\n"
	    "  to t1s local\n"
	    "  id 0x18daf200\n"
	    "  map 63 0:255 0xff:0\n"
	    "  min_interval 0\n"
	    "  timeout 1000 00 01 02 03 04 05 06 07 08 09 0a 0B\n"
	    "end\n"
	    "route x\n"
	    "  from t1s 0x7ff\n"
	    "  to can\n"
	    "  fd 1\n"
	    "  brs 0\n"
	    "end";
	static const uint8_t dst[6] = { 0x02, 0, 0, 0, 0, 0x0a };
	static const uint8_t peer[4] = { 192, 0, 2, 255 };
	static const uint8_t tdata[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10,
		11 };
	struct gw_route *r;
	struct msgs m;

	if (!T_EQ_U32(parse(text, &m), 0)) {
		t_diag("%s", m.last);
		return;
	}
	T_EQ_U32(m.errors + m.warnings, 0);
	T_ASSERT(strcmp(conf.can_if, "can1") == 0);
	T_ASSERT(strcmp(conf.can_sock, "") == 0);
	T_ASSERT(strcmp(conf.t1s_if, "lan865x1") == 0);
	T_EQ_U32(conf.t1s_mode, CONF_T1S_UDP);
	T_ASSERT(strcmp(conf.t1s_bpf, "/alt/dev/bpf") == 0);
	T_EQ_BYTES(conf.t1s_dst, dst, 6);
	T_ASSERT(conf.has_t1s_peer);
	T_EQ_BYTES(conf.t1s_peer, peer, 4);
	T_ASSERT(strcmp(conf.t1s_sock, "/alt") == 0);
	T_EQ_U32(conf.bus_id, 31);
	T_EQ_U32(conf.stream_index, 65535);
	T_EQ_U32(conf.local_port, 17221);
	T_ASSERT(strcmp(conf.app_channel, "t1s-gateway") == 0);
	T_EQ_U32(conf.status_interval_ms, 100);
	T_EQ_U32(conf.reopen_ms, 250);
	T_EQ_U32(conf.log_level, GW_LOG_DEBUG);
	if (!T_EQ_U32(conf.nroutes, 2))
		return;

	r = &conf.routes[0];
	T_ASSERT(strcmp(r->name, "diag") == 0);
	T_EQ_U32(r->from, GW_BUS_CAN);
	T_EQ_U32(r->match_id, 0x18daf100);
	T_EQ_U32(r->mask, 0x1fffff00);
	T_ASSERT(r->eff);
	T_EQ_U32(r->to, ROUTE_TO(GW_BUS_T1S) | ROUTE_TO(GW_BUS_LOCAL));
	T_ASSERT(r->out_id == 0x18daf200);
	T_ASSERT(r->out_fd == ROUTE_KEEP && r->out_brs == ROUTE_KEEP);
	T_EQ_U32(r->map_byte, 63);
	T_EQ_U32(r->map_n, 2);
	T_EQ_U32(r->map_from[0], 0);
	T_EQ_U32(r->map_to[0], 255);
	T_EQ_U32(r->map_from[1], 255);
	T_EQ_U32(r->map_to[1], 0);
	T_EQ_U32(r->min_interval_ms, 0);
	T_EQ_U32(r->timeout_ms, 1000);
	/* The timeout frame takes the new id; over 8 bytes it is CAN FD. */
	T_EQ_U32(r->timeout_frame.id, 0x18daf200);
	T_EQ_U32(r->timeout_frame.flags, GW_F_EFF | GW_F_FD);
	T_EQ_U32(r->timeout_frame.len, 12);
	T_EQ_BYTES(r->timeout_frame.data, tdata, 12);

	r = &conf.routes[1];
	T_EQ_U32(r->from, GW_BUS_T1S);
	T_EQ_U32(r->match_id, 0x7ff);
	T_EQ_U32(r->mask, GW_SFF_MASK);
	T_ASSERT(!r->eff);
	T_EQ_U32(r->to, ROUTE_TO(GW_BUS_CAN));
	T_ASSERT(r->out_id == ROUTE_KEEP);
	T_ASSERT(r->out_fd == 1 && r->out_brs == 0);
	T_EQ_U32(r->map_n, 0);
	T_EQ_U32(r->timeout_ms, 0);
}

/* Without an id rewrite, the timeout frame takes the matched id. */
static void
test_timeout_frame_id(void)
{
	struct msgs m;

	T_EQ_U32(parse("route r\nfrom t1s 0x120\nto can\ntimeout 10 01\nend\n",
		     &m),
	    0);
	T_EQ_U32(conf.routes[0].timeout_frame.id, 0x120);
	T_EQ_U32(conf.routes[0].timeout_frame.flags, 0);
	T_EQ_U32(conf.routes[0].timeout_frame.len, 1);
	/* No bytes: a frame without payload. */
	T_EQ_U32(parse("route r\nfrom t1s 0x120\nto can\ntimeout 10\nend\n",
		     &m),
	    0);
	T_EQ_U32(conf.routes[0].timeout_frame.len, 0);
}

/* A route may send back to its own bus with an id no route matches. */
static void
test_same_bus_allowed(void)
{
	struct msgs m;

	T_EQ_U32(parse("route a\nfrom t1s 0x120\nto can t1s\nid 0x220\nend\n"
		       "route b\nfrom can 0x220\nto local\nend\n"
		       "route c\nfrom t1s 0x220 eff\nto can\nend\n",
		     &m),
	    0);
	T_EQ_U32(m.errors + m.warnings, 0);
}

static void
test_demo_file(void)
{
	struct gw_route *r;
	struct msgs m;

	memset(&m, 0, sizeof(m));
	if (!T_EQ_U32(conf_load(&conf, DEMO_CONF, collect, &m), 0)) {
		t_diag("%s", m.last);
		return;
	}
	T_EQ_U32(m.errors + m.warnings, 0);
	T_ASSERT(strcmp(conf.can_sock, "/can") == 0);
	T_ASSERT(strcmp(conf.t1s_bpf, "/alt/dev/bpf") == 0);
	T_EQ_U32(conf.local_port, 17221);
	T_EQ_U32(conf.status_interval_ms, 100);
	if (!T_EQ_U32(conf.nroutes, 2))
		return;

	r = &conf.routes[0];
	T_ASSERT(strcmp(r->name, "stalk") == 0);
	T_EQ_U32(r->from, GW_BUS_T1S);
	T_EQ_U32(r->match_id, 0x120);
	T_EQ_U32(r->to, ROUTE_TO(GW_BUS_CAN) | ROUTE_TO(GW_BUS_T1S));
	T_ASSERT(r->out_id == 0x220 && r->out_fd == 1 && r->out_brs == 1);
	T_EQ_U32(r->map_n, 4);
	T_EQ_U32(r->min_interval_ms, 20);
	T_EQ_U32(r->timeout_ms, 500);
	T_EQ_U32(r->timeout_frame.id, 0x220);
	T_EQ_U32(r->timeout_frame.len, 2);

	r = &conf.routes[1];
	T_ASSERT(strcmp(r->name, "speed") == 0);
	T_EQ_U32(r->from, GW_BUS_CAN);
	T_EQ_U32(r->to, ROUTE_TO(GW_BUS_T1S) | ROUTE_TO(GW_BUS_LOCAL));
	T_EQ_U32(r->min_interval_ms, 50);
}

static void
test_layers_file(void)
{
	struct gw_route *r;
	struct msgs m;

	memset(&m, 0, sizeof(m));
	if (!T_EQ_U32(conf_load(&conf, LAYERS_CONF, collect, &m), 0)) {
		t_diag("%s", m.last);
		return;
	}
	T_EQ_U32(m.errors + m.warnings, 0);
	T_ASSERT(strcmp(conf.can_if, "can0") == 0);
	T_ASSERT(strcmp(conf.can_sock, "/can") == 0);
	T_ASSERT(strcmp(conf.t1s_if, "lan865x0") == 0);
	T_ASSERT(strcmp(conf.t1s_bpf, "/alt/dev/bpf") == 0);
	T_EQ_U32(conf.bus_id, 1);
	T_EQ_U32(conf.local_port, 0);
	T_EQ_U32(conf.status_interval_ms, 100);
	T_ASSERT(strcmp(conf.app_channel, "t1s-gateway") == 0);
	if (!T_EQ_U32(conf.nroutes, 1))
		return;

	r = &conf.routes[0];
	T_ASSERT(strcmp(r->name, "speed") == 0);
	T_EQ_U32(r->from, GW_BUS_CAN);
	T_EQ_U32(r->match_id, 0x330);
	T_EQ_U32(r->mask, GW_SFF_MASK);
	T_EQ_U32(r->to, ROUTE_TO(GW_BUS_T1S));
	T_ASSERT(r->out_id == ROUTE_KEEP);
	T_EQ_U32(r->map_n, 0);
	T_EQ_U32(r->min_interval_ms, 0);
	T_EQ_U32(r->timeout_ms, 0);
}

static void
test_warn_fd_to_classic(void)
{
	struct msgs m;

	T_EQ_U32(parse("route r\nfrom t1s 0x120\nto can\nfd 0\nend\n", &m), 0);
	T_EQ_U32(m.errors, 0);
	T_EQ_U32(m.warnings, 1);
	t_eq_str(m.last,
	    NAME ":5: warning: route r: fd 0: CAN FD frames "
		 "longer than 8 bytes will be dropped");
}

#define R "route r\nfrom t1s 0x120\nto can\n"

/* Errors found on one line or at the end of a block or the file. */
static const struct {
	const char *text, *msg;
} errors[] = {
	/* Values. */
	{ "bus_id x\n", "t.conf:1: bus_id: 'x' is not a number" },
	{ "bus_id 0x\n", "t.conf:1: bus_id: '0x' is not a number" },
	{ "bus_id -1\n", "t.conf:1: bus_id: '-1' is not a number" },
	{ "bus_id 32\n", "t.conf:1: bus_id: 32 is out of range (0 to 31)" },
	{ "status_interval 4294967296\n",
	    "t.conf:1: status_interval: '4294967296' is not a number" },
	{ "reopen 0\n",
	    "t.conf:1: reopen: 0 is out of range (1 to 4294967295)" },
	{ "stream_index 0x10000\n",
	    "t.conf:1: stream_index: 0x10000 is out of range (0 to 65535)" },
	{ "local_port 65536\n",
	    "t.conf:1: local_port: 65536 is out of range (0 to 65535)" },
	{ "can\n", "t.conf:1: can needs one value" },
	{ "can a b\n", "t.conf:1: can needs one value" },
	{ "can abcdefghijklmnop\n",
	    "t.conf:1: can: interface name 'abcdefghijklmnop' is too long "
	    "(limit 15 characters)" },
	{ "t1s_bpf dev/bpf\n",
	    "t.conf:1: t1s_bpf: 'dev/bpf' is not an absolute path" },
	{ "t1s_bpf \"\"\n",
	    "t.conf:1: t1s_bpf: '\"\"' is not an absolute "
	    "path" },
	{ "can_sock can\n",
	    "t.conf:1: can_sock: 'can' is not an absolute "
	    "path" },
	{ "t1s_mode raw\n", "t.conf:1: t1s_mode: 'raw' is not l2 or udp" },
	{ "app_channel /dev/name\n",
	    "t.conf:1: app_channel: '/dev/name' is not a name (letters, "
	    "digits, '.', '_' and '-', not starting with '.')" },
	{ "app_channel ..\n",
	    "t.conf:1: app_channel: '..' is not a name (letters, digits, "
	    "'.', '_' and '-', not starting with '.')" },
	{ "app_channel a/b\n",
	    "t.conf:1: app_channel: 'a/b' is not a name (letters, digits, "
	    "'.', '_' and '-', not starting with '.')" },
	{ "app_channel abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuv\n",
	    "t.conf:1: app_channel: name is too long (limit 47 characters)" },
	{ "t1s_dst 91:e0:f0:00:01\n",
	    "t.conf:1: t1s_dst: '91:e0:f0:00:01' is not a MAC address "
	    "(such as 02:00:00:00:00:01)" },
	{ "t1s_dst 91:e0:f0:00:01:0g\n",
	    "t.conf:1: t1s_dst: '91:e0:f0:00:01:0g' is not a MAC address "
	    "(such as 02:00:00:00:00:01)" },
	{ "t1s_dst 91-e0-f0-00-01-00\n",
	    "t.conf:1: t1s_dst: '91-e0-f0-00-01-00' is not a MAC address "
	    "(such as 02:00:00:00:00:01)" },
	{ "t1s_dst 91:e0:f0:00:01:000\n",
	    "t.conf:1: t1s_dst: '91:e0:f0:00:01:000' is not a MAC address "
	    "(such as 02:00:00:00:00:01)" },
	{ "t1s_dst 91:e0:f0:00:01:\n",
	    "t.conf:1: t1s_dst: '91:e0:f0:00:01:' is not a MAC address "
	    "(such as 02:00:00:00:00:01)" },
	{ "t1s_dst 1:e0:f0:00:01:00\n",
	    "t.conf:1: t1s_dst: '1:e0:f0:00:01:00' is not a MAC address "
	    "(such as 02:00:00:00:00:01)" },
	{ "t1s_peer 192.0.2\n",
	    "t.conf:1: t1s_peer: '192.0.2' is not an IPv4 address" },
	{ "t1s_peer 192.0.2.256\n",
	    "t.conf:1: t1s_peer: '192.0.2.256' is not an IPv4 address" },
	{ "t1s_peer 192.0.2.1.\n",
	    "t.conf:1: t1s_peer: '192.0.2.1.' is not an IPv4 address" },
	{ "t1s_peer 192.0.2.0001\n",
	    "t.conf:1: t1s_peer: '192.0.2.0001' is not an IPv4 address" },
	{ "t1s_peer 192..2.1\n",
	    "t.conf:1: t1s_peer: '192..2.1' is not an IPv4 address" },
	{ "log trace\n",
	    "t.conf:1: log: 'trace' is not error, warn, info or debug" },

	/* Lines and keys. */
	{ "foo 1\n", "t.conf:1: unknown key 'foo'" },
	{ "can can0\ncan can1\n", "t.conf:2: can is given twice" },
	{ "from t1s 0x120\n", "t.conf:1: from belongs in a route block" },
	{ "route r\ncan can0\n",
	    "t.conf:2: can does not belong in route r (missing end?)" },
	{ "route r\nto can\nto t1s\n", "t.conf:3: to is given twice" },

	/* Route blocks. */
	{ "route\n", "t.conf:1: route needs a name" },
	{ "route a b\n", "t.conf:1: route needs a name" },
	{ "route abcdefghijklmnopqrstuvwx\n",
	    "t.conf:1: route name 'abcdefghijklmnopqrstuvwx' is too long "
	    "(limit 23 characters)" },
	{ R "end\nroute r\n",
	    "t.conf:5: route r is already defined on line 1" },
	{ "route r\nroute s\n",
	    "t.conf:2: route inside route r (missing end?)" },
	{ "end\n", "t.conf:1: end without route" },
	{ "route r\nend now\n", "t.conf:2: end takes no value" },
	{ "route r\nto can\nend\n", "t.conf:3: route r needs from" },
	{ "route r\nfrom t1s 0x120\nend\n", "t.conf:3: route r needs to" },
	{ "route r\nfrom t1s 0x120\n", "t.conf:1: route r has no end" },

	/* from */
	{ "route r\nfrom t1s\n",
	    "t.conf:2: from needs a bus and an id[/mask], then optionally "
	    "eff" },
	{ "route r\nfrom t1s 1 eff x\n",
	    "t.conf:2: from needs a bus and an id[/mask], then optionally "
	    "eff" },
	{ "route r\nfrom local 0x1\n",
	    "t.conf:2: from: frames never come in on local" },
	{ "route r\nfrom eth 0x1\n",
	    "t.conf:2: from: 'eth' is not can or "
	    "t1s" },
	{ "route r\nfrom can 0x1 ext\n", "t.conf:2: from: 'ext' is not eff" },
	{ "route r\nfrom can 0x800\n",
	    "t.conf:2: from: id: 0x800 is out of range (0 to 2047)" },
	{ "route r\nfrom can 0x20000000 eff\n",
	    "t.conf:2: from: id: 0x20000000 is out of range (0 to "
	    "536870911)" },
	{ "route r\nfrom can 0x1/0x800\n",
	    "t.conf:2: from: mask: 0x800 is out of range (0 to 2047)" },
	{ "route r\nfrom can 0x123/0x700\n",
	    "t.conf:2: from: id 0x123 has bits outside the mask 0x700, so "
	    "it never matches" },

	/* to */
	{ "route r\nto\n", "t.conf:2: to needs at least one bus" },
	{ "route r\nto eth\n",
	    "t.conf:2: to: 'eth' is not can, t1s or "
	    "local" },
	{ "route r\nto can can\n", "t.conf:2: to: can is listed twice" },

	/* id, fd, brs */
	{ "route r\nid 0x20000000\n",
	    "t.conf:2: id: 0x20000000 is out of range (0 to 536870911)" },
	{ R "id 0x800\nend\n",
	    "t.conf:5: route r: id 0x800 does not fit an 11-bit "
	    "identifier" },
	{ "route r\nfd 2\n", "t.conf:2: fd: 2 is out of range (0 to 1)" },
	{ "route r\nbrs 2\n", "t.conf:2: brs: 2 is out of range (0 to 1)" },
	{ "route r\nfrom can 0x330\nto t1s\nfd 1\nend\n",
	    "t.conf:5: route r: fd and brs apply to frames sent on can, and "
	    "the route does not send to can" },
	{ "route r\nfrom can 0x330\nto t1s\nbrs 1\nend\n",
	    "t.conf:5: route r: fd and brs apply to frames sent on can, and "
	    "the route does not send to can" },
	{ R "fd 0\nbrs 1\nend\n",
	    "t.conf:6: route r: brs 1 needs CAN FD frames, but fd is 0" },

	/* map */
	{ "route r\nmap 0\n",
	    "t.conf:2: map needs a byte index and at least one from:to "
	    "pair" },
	{ "route r\nmap 0 0:0 1:1 2:2 3:3 4:4 5:5 6:6 7:7 8:8\n",
	    "t.conf:2: map: too many pairs (limit 8)" },
	{ "route r\nmap 64 1:2\n",
	    "t.conf:2: map: byte: 64 is out of range (0 to 63)" },
	{ "route r\nmap 0 1\n", "t.conf:2: map: '1' is not a from:to pair" },
	{ "route r\nmap 0 256:1\n",
	    "t.conf:2: map: from: 256 is out of range (0 to 255)" },
	{ "route r\nmap 0 1:x\n", "t.conf:2: map: to: 'x' is not a number" },
	{ "route r\nmap 0 1:2 0x1:3\n",
	    "t.conf:2: map: 0x1 is mapped "
	    "twice" },

	/* min_interval, timeout */
	{ "route r\nmin_interval x\n",
	    "t.conf:2: min_interval: 'x' is not a number" },
	{ "route r\nmin_interval\n",
	    "t.conf:2: min_interval needs one "
	    "value" },
	{ "route r\ntimeout\n",
	    "t.conf:2: timeout needs a time in ms, then the frame's "
	    "bytes" },
	{ "route r\ntimeout 0\n",
	    "t.conf:2: timeout: 0 is out of range (1 to 4294967295)" },
	{ "route r\ntimeout 500 00 01 02 03 04 05 06 07 08\n",
	    "t.conf:2: timeout: 9 bytes is not a CAN FD length (0 to 8, 12, "
	    "16, 20, 24, 32, 48 or 64)" },
	{ "route r\ntimeout 500 0\n",
	    "t.conf:2: timeout: '0' is not a byte (two hex digits)" },
	{ "route r\ntimeout 500 0x0\n",
	    "t.conf:2: timeout: '0x0' is not a byte (two hex digits)" },
	{ "route r\ntimeout 500 g0\n",
	    "t.conf:2: timeout: 'g0' is not a byte (two hex digits)" },
	{ "route r\ntimeout 500 0g\n",
	    "t.conf:2: timeout: '0g' is not a byte (two hex digits)" },
	{ R "min_interval 500\ntimeout 500\nend\n",
	    "t.conf:6: route r: timeout must be longer than min_interval" },
	{ "route r\nfrom t1s 0x120/0x7f0\nto can\ntimeout 500\nend\n",
	    "t.conf:5: route r: the timeout frame needs a fixed id: give id, "
	    "or match one id" },
	{ R "fd 0\ntimeout 500 00 01 02 03 04 05 06 07 08 09 0a 0b\nend\n",
	    "t.conf:6: route r: the timeout frame is longer than 8 bytes, "
	    "but fd is 0" },

	/* Checks of the whole file. */
	{ "route r\nfrom t1s 0x120\nto t1s\nend\n",
	    "t.conf:1: route r sends to its own source bus t1s, which needs "
	    "an id rewrite" },
	{ "route r\nfrom t1s 0x100/0x700\nto t1s\nid 0x150\nend\n",
	    "t.conf:1: route r sends id 0x150 back to t1s, where route r "
	    "matches it" },
	{ "route a\nfrom t1s 0x120\nto can t1s\nid 0x220\nend\n"
	  "route b\nfrom t1s 0x220\nto can\nend\n",
	    "t.conf:1: route a sends id 0x220 back to t1s, where route b "
	    "matches it" },
	{ "t1s_mode udp\n", "t.conf:1: t1s_mode udp needs t1s_peer" },
};

static void
test_errors(void)
{
	size_t i;

	for (i = 0; i < sizeof(errors) / sizeof(errors[0]); i++)
		check_error(errors[i].text, errors[i].msg);
}

/* Limits that need long input. */
static void
test_limits(void)
{
	static char text[CONF_MAX_ROUTES * 64 + 64];
	char line[CONF_LINE_MAX + 2];
	struct msgs m;
	size_t n;
	int i;

	/* 255 characters is the longest line; 256 is too long. */
	memset(line, ' ', CONF_LINE_MAX - 1);
	memcpy(line, "log warn", 8);
	line[CONF_LINE_MAX - 1] = '\0';
	T_EQ_U32(parse(line, &m), 0);
	T_EQ_U32(conf.log_level, GW_LOG_WARN);
	line[CONF_LINE_MAX - 1] = ' ';
	line[CONF_LINE_MAX] = '\0';
	check_error(line, "t.conf:1: line is too long (limit 255 characters)");

	/* A path of 63 characters fits; 64 does not. */
	memset(line, 'a', sizeof(line));
	memcpy(line, "t1s_bpf /", 9);
	line[9 + 62] = '\0';
	T_EQ_U32(parse(line, &m), 0);
	T_EQ_U32(strlen(conf.t1s_bpf), 63);
	line[9 + 62] = 'a';
	line[9 + 63] = '\0';
	check_error(line,
	    "t.conf:1: t1s_bpf: path is too long (limit 63 "
	    "characters)");

	/* At most 66 words on a line. */
	n = 0;
	for (i = 0; i < 67; i++)
		n += (size_t)sprintf(line + n, "w ");
	check_error(line, "t.conf:1: too many words (limit 66)");

	/* At most 32 routes. */
	n = 0;
	for (i = 0; i <= CONF_MAX_ROUTES; i++)
		n += (size_t)sprintf(text + n,
		    "route r%d\nfrom can %d\nto t1s\nend\n", i, i);
	check_error(text, "t.conf:129: too many routes (limit 32)");
}

static void
test_nul_byte(void)
{
	static const char text[] = "log info\nlog\0info\n";
	struct msgs m;

	memset(&m, 0, sizeof(m));
	T_EQ_U32(conf_parse(&conf, text, sizeof(text) - 1, NAME, collect, &m),
	    EINVAL);
	t_eq_str(m.last, "t.conf:2: line holds a NUL byte");
}

/* Parsing without a message callback still returns the result. */
static void
test_no_callback(void)
{
	static const char bad[] = "foo\n";
	static const char good[] = "log warn\n";

	T_EQ_U32(conf_parse(&conf, bad, sizeof(bad) - 1, NAME, NULL, NULL),
	    EINVAL);
	T_EQ_U32(conf_parse(&conf, good, sizeof(good) - 1, NAME, NULL, NULL),
	    0);
	T_EQ_U32(conf.log_level, GW_LOG_WARN);
}

static void
test_load_errors(void)
{
	static const char big[] = T_BUILD_DIR "/big.conf";
	static const char missing[] = T_BUILD_DIR "/missing.conf";
	struct msgs m;
	FILE *fp;
	int i;

	memset(&m, 0, sizeof(m));
	remove(missing);
	T_EQ_U32(conf_load(&conf, missing, collect, &m), ENOENT);
	T_EQ_U32(m.errors, 1);
	T_ASSERT(strncmp(m.last, missing, strlen(missing)) == 0);

	/* A file one byte over the limit. */
	fp = fopen(big, "wb");
	if (!T_ASSERT(fp != NULL))
		return;
	for (i = 0; i < CONF_FILE_MAX; i++)
		fputc('\n', fp);
	fclose(fp);
	memset(&m, 0, sizeof(m));
	T_EQ_U32(conf_load(&conf, big, collect, &m), 0);
	fp = fopen(big, "ab");
	if (!T_ASSERT(fp != NULL))
		return;
	fputc('\n', fp);
	fclose(fp);
	memset(&m, 0, sizeof(m));
	T_EQ_U32(conf_load(&conf, big, collect, &m), EFBIG);
	t_eq_str(m.last,
	    T_BUILD_DIR "/big.conf: file is too large (limit "
			"65536 bytes)");
	T_EQ_U32(conf_load(&conf, big, NULL, NULL), EFBIG);
	T_EQ_U32(conf_load(&conf, missing, NULL, NULL), ENOENT);
	remove(big);

	/* A directory opens but cannot be read. */
	memset(&m, 0, sizeof(m));
	T_ASSERT(conf_load(&conf, T_BUILD_DIR, collect, &m) != 0);
	T_EQ_U32(m.errors, 1);
	T_ASSERT(
	    strncmp(m.last, T_BUILD_DIR ": ", strlen(T_BUILD_DIR) + 2) == 0);
}

/* Every key that takes one value says so when given none or two. */
static void
test_one_value_keys(void)
{
	static const char *const keys[] = { "can", "can_sock", "t1s",
		"t1s_mode", "t1s_bpf", "t1s_dst", "t1s_peer", "t1s_sock",
		"bus_id", "stream_index", "local_port", "app_channel",
		"status_interval", "reopen", "log" };
	static const char *const route_keys[] = { "id", "fd", "brs",
		"min_interval" };
	char text[128], msg[128];
	size_t i;

	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		snprintf(msg, sizeof(msg), "t.conf:1: %s needs one value",
		    keys[i]);
		snprintf(text, sizeof(text), "%s\n", keys[i]);
		check_error(text, msg);
		snprintf(text, sizeof(text), "%s 1 2\n", keys[i]);
		check_error(text, msg);
	}
	for (i = 0; i < sizeof(route_keys) / sizeof(route_keys[0]); i++) {
		snprintf(msg, sizeof(msg), "t.conf:2: %s needs one value",
		    route_keys[i]);
		snprintf(text, sizeof(text), "route r\n%s 1 2\n",
		    route_keys[i]);
		check_error(text, msg);
	}
}

/* "" turns the app channel off; a name may hold "." after its start. */
static void
test_app_channel(void)
{
	struct msgs m;

	T_EQ_U32(parse("app_channel \"\"\n", &m), 0);
	T_ASSERT(strcmp(conf.app_channel, "") == 0);
	T_EQ_U32(parse("app_channel zw.gw_1-A\n", &m), 0);
	T_ASSERT(strcmp(conf.app_channel, "zw.gw_1-A") == 0);
	T_EQ_U32(parse("app_channel "
		       "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstu\n",
		     &m),
	    0);
	T_EQ_U32(strlen(conf.app_channel), CONF_NAME_MAX - 1);
}

static void
test_bus_names(void)
{
	T_ASSERT(strcmp(conf_bus_name(GW_BUS_CAN), "can") == 0);
	T_ASSERT(strcmp(conf_bus_name(GW_BUS_T1S), "t1s") == 0);
	T_ASSERT(strcmp(conf_bus_name(GW_BUS_LOCAL), "local") == 0);
	T_ASSERT(strcmp(conf_bus_name(GW_BUS_N), "?") == 0);
}

static const struct t_case cases[] = {
	T_CASE(test_defaults),
	T_CASE(test_every_key),
	T_CASE(test_timeout_frame_id),
	T_CASE(test_same_bus_allowed),
	T_CASE(test_demo_file),
	T_CASE(test_layers_file),
	T_CASE(test_warn_fd_to_classic),
	T_CASE(test_errors),
	T_CASE(test_limits),
	T_CASE(test_nul_byte),
	T_CASE(test_no_callback),
	T_CASE(test_load_errors),
	T_CASE(test_one_value_keys),
	T_CASE(test_app_channel),
	T_CASE(test_bus_names),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
