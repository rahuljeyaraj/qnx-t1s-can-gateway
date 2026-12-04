/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * gw-app: a test tool that plays a local process on the gateway's app
 * channel. It waits for frames with ZW_GW_WAIT and prints them, or sends
 * frames with ZW_GW_SEND.
 */

/*
 * The use message, read by usemsg at link time (see the Makefile); not
 * compiled.
 */
/* clang-format off */
#ifdef __USAGE
%C - wait for and send frames on the app channel of t1s-gateway (test tool)

%C [-a name] [-n count] -w bus:id[,bus:id]...
%C [-a name] [-f] [-n count] [-t ms] bus id [data]
%C -V

With -w, waits for frames of the given buses and identifiers (bus can
or t1s, identifier hexadecimal, such as can:0x320,t1s:0x130; at most
16), and prints one line for each: bus, identifier, [length], bytes,
and fd for a CAN FD frame. It also prints "bus_up" with the bus bits
(bit 0 CAN, bit 1 10BASE-T1S) when they change, and "dropped" with the
number of wanted frames that were lost before it read them.

Otherwise sends one frame on bus with identifier id (hexadecimal) and
data (hexadecimal digits, two per byte, such as 0102030405).

Options:
 -a name   The name of the channel (default t1s-gateway).
 -f        Send a CAN FD frame (with bit rate switching on CAN).
 -n count  Waiting: exit after count frames. Sending: send count frames
           (default 1).
 -t ms     Sending: wait ms milliseconds between frames (default 100).
 -V        Print the version and exit.

Exit status: 0 on success; 1 on an error, such as a frame the gateway
refused (the error is printed).
#endif
/* clang-format on */

#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "gw_app_msg.h"
#include "version.h"

#ifndef GW_VERSION
#error "GW_VERSION is not defined; it is set in src/version.h"
#endif

    static const char *progname = "gw-app";

static _Noreturn void
usage(void)
{
	fprintf(stderr,
	    "usage: %s [-a name] [-n count] -w bus:id[,bus:id]...\n"
	    "       %s [-a name] [-f] [-n count] [-t ms] bus id [data]\n"
	    "       %s -V\n",
	    progname, progname, progname);
	exit(EXIT_FAILURE);
}

static _Noreturn void
fail(const char *what, int error)
{
	fprintf(stderr, "%s: %s: %s\n", progname, what, strerror(error));
	exit(EXIT_FAILURE);
}

/* Parses "can" or "t1s". Returns ZW_BUS_*, or -1. */
static int
parse_bus(const char *s, size_t len)
{
	if (len == 3 && strncmp(s, "can", 3) == 0)
		return (ZW_BUS_CAN);
	if (len == 3 && strncmp(s, "t1s", 3) == 0)
		return (ZW_BUS_T1S);
	return (-1);
}

/* Parses an 11-bit identifier in hexadecimal. Returns false if bad. */
static bool
parse_id(const char *s, uint32_t *id)
{
	unsigned long v;
	char *end;

	errno = 0;
	v = strtoul(s, &end, 16);
	if (errno != 0 || end == s || *end != '\0' || v > 0x7ff)
		return (false);
	*id = (uint32_t)v;
	return (true);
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

/* Parses "bus:id,bus:id..." into req. Returns false if bad. */
static bool
parse_subs(char *s, zw_gw_wait_t *req)
{
	char *item, *colon, *save = NULL;
	int bus;

	for (item = strtok_r(s, ",", &save); item != NULL;
	     item = strtok_r(NULL, ",", &save)) {
		colon = strchr(item, ':');
		if (colon == NULL || req->count == 16)
			return (false);
		bus = parse_bus(item, (size_t)(colon - item));
		if (bus < 0 || !parse_id(colon + 1, &req->sub[req->count].id))
			return (false);
		req->sub[req->count].bus = (uint8_t)bus;
		req->count++;
	}
	return (req->count != 0);
}

static const char *
bus_name(uint8_t bus)
{
	return (bus == ZW_BUS_CAN ? "can" : bus == ZW_BUS_T1S ? "t1s" : "?");
}

/* Waits for frames and prints them, until count frames (0 = for ever). */
static void
wait_frames(int coid, zw_gw_wait_t *req, unsigned long count)
{
	zw_gw_wait_reply_t rep;
	unsigned long seen = 0;
	bool first = true;
	unsigned i, j;

	req->hdr.type = ZW_GW_WAIT;
	req->after_seq = 0;
	for (;;) {
		if (MsgSend(coid, req, sizeof(*req), &rep, sizeof(rep)) == -1) {
			if (errno == EINTR)
				continue;
			fail("ZW_GW_WAIT", errno);
		}
		if (first || rep.bus_up != req->bus_up)
			printf("bus_up %u\n", (unsigned)rep.bus_up);
		first = false;
		if (rep.dropped != 0)
			printf("dropped %u\n", (unsigned)rep.dropped);
		for (i = 0; i < rep.count && i < 8; i++) {
			printf("%s %03x [%u]", bus_name(rep.f[i].bus),
			    (unsigned)rep.f[i].id, (unsigned)rep.f[i].len);
			for (j = 0; j < rep.f[i].len && j < 64; j++)
				printf(" %02x", rep.f[i].data[j]);
			printf("%s\n", rep.f[i].fd ? " fd" : "");
			if (count != 0 && ++seen == count) {
				fflush(stdout);
				return;
			}
		}
		fflush(stdout);
		req->after_seq = rep.last_seq;
		req->bus_up = rep.bus_up;
	}
}

int
main(int argc, char **argv)
{
	const char *name = "t1s-gateway", *data;
	unsigned long count = 0, interval_ms = 100, i;
	struct timespec ts;
	zw_gw_wait_t req;
	zw_gw_send_t msg;
	char *subs = NULL, *end;
	bool fd = false;
	int bus, ch, coid, hi, lo;

	memset(&req, 0, sizeof(req));
	memset(&msg, 0, sizeof(msg));
	while ((ch = getopt(argc, argv, "a:fn:t:w:V")) != -1) {
		switch (ch) {
		case 'a':
			name = optarg;
			break;
		case 'f':
			fd = true;
			break;
		case 'n':
			count = strtoul(optarg, &end, 10);
			if (*end != '\0' || count == 0)
				usage();
			break;
		case 't':
			interval_ms = strtoul(optarg, &end, 10);
			if (*end != '\0')
				usage();
			break;
		case 'w':
			subs = optarg;
			break;
		case 'V':
			printf("%s %s\n", progname, GW_VERSION);
			return (EXIT_SUCCESS);
		default:
			usage();
		}
	}

	if (subs != NULL) {
		if (optind != argc || fd || !parse_subs(subs, &req))
			usage();
	} else {
		if (argc - optind < 2 || argc - optind > 3)
			usage();
		bus = parse_bus(argv[optind], strlen(argv[optind]));
		if (bus < 0 || !parse_id(argv[optind + 1], &msg.f.id))
			usage();
		msg.hdr.type = ZW_GW_SEND;
		msg.f.bus = (uint8_t)bus;
		msg.f.fd = fd ? 1 : 0;
		data = argc - optind == 3 ? argv[optind + 2] : "";
		if (strlen(data) % 2 != 0 || strlen(data) / 2 > 64)
			usage();
		for (i = 0; data[2 * i] != '\0'; i++) {
			hi = hex_digit(data[2 * i]);
			lo = hex_digit(data[2 * i + 1]);
			if (hi < 0 || lo < 0)
				usage();
			msg.f.data[i] = (uint8_t)(hi << 4 | lo);
		}
		msg.f.len = (uint8_t)i;
	}

	coid = name_open(name, 0);
	if (coid == -1)
		fail(name, errno);

	if (subs != NULL) {
		wait_frames(coid, &req, count);
		name_close(coid);
		return (EXIT_SUCCESS);
	}

	if (count == 0)
		count = 1;
	ts.tv_sec = (time_t)(interval_ms / 1000);
	ts.tv_nsec = (long)(interval_ms % 1000) * 1000000L;
	for (i = 0; i < count; i++) {
		if (i != 0)
			nanosleep(&ts, NULL);
		if (MsgSend(coid, &msg, sizeof(msg), NULL, 0) == -1)
			fail("ZW_GW_SEND", errno);
	}
	name_close(coid);
	return (EXIT_SUCCESS);
}
