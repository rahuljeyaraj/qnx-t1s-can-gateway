/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * gw-inject: a test tool that plays the 10BASE-T1S side of the gateway.
 * It sends CAN frames as IEEE 1722 ACF CAN Brief messages, or listens and
 * prints the ones it receives, over raw Ethernet (BPF) or UDP. It uses
 * the gateway's own 10BASE-T1S port and codec.
 */

/*
 * The use message, read by usemsg at link time (see the Makefile); not
 * compiled.
 */
/* clang-format off */
#ifdef __USAGE
%C - send and receive IEEE 1722 ACF CAN messages (test tool)

%C [options] -u address id [data]
%C [options] -b bpf id [data]
%C -l [options] -u address
%C -l [options] -b bpf
%C -V

Sends one CAN frame with identifier id (hexadecimal, such as 0x120) and
data (hexadecimal digits, two per byte, such as 0207) in one IEEE 1722
packet, or with -l prints each CAN frame received, one line each:
identifier, [length], bytes, flags.

Transport:
 -u address  UDP. Sending: the destination address. Listening: the
             local address to receive on (0.0.0.0 for any).
 -p port     UDP port (default 17220).
 -S prefix   io-sock instance of the UDP socket, such as /t1s (default:
             the SOCK environment variable).
 -b bpf      Raw Ethernet through this BPF device, such as /t1s/dev/bpf.
 -i ifname   The 10BASE-T1S interface (default lan865x0).
 -d mac      Raw Ethernet: destination (default 91:e0:f0:00:01:00).

Frame:
 -e          29-bit identifier.
 -r          Remote frame (no data).
 -f          CAN FD frame.
 -s          CAN FD bit rate switch.
 -k bus_id   ACF can_bus_id, 0 to 31 (default 1). Listening: print only
             this bus (default: every bus).
 -x id       The NTSCF stream_id, hexadecimal (default
             0x0200000000020001).
 -n count    Sending: send count frames (default 1). Listening: exit
             after count frames.
 -t ms       Sending: wait ms milliseconds between frames (default 100).
 -w ms       Listening: exit after ms milliseconds.

 -V          Print the version and exit.

Exit status: 0 on success; 1 on an error, or if -n frames did not arrive
within -w.
#endif
/* clang-format on */

#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "acf.h"
#include "conf.h"
#include "gw_eth.h"
#include "gw_frame.h"
#include "gw_qnx.h"
#include "version.h"

#ifndef GW_VERSION
#error "GW_VERSION is not defined; it is set in src/version.h"
#endif

	static const char *progname = "gw-inject";

/* The default stream_id: a locally administered EUI-48, index 1. */
#define DEFAULT_STREAM_ID 0x0200000000020001ULL
#define DEFAULT_BUS_ID	  1
#define DEFAULT_INTERVAL  100
/* IEEE 1722 multicast destination used by the gateway by default. */
static const uint8_t default_dst[CONF_MAC_LEN] = { 0x91, 0xe0, 0xf0, 0x00, 0x01,
	0x00 };

static unsigned long received;

/* The full text is in the use message: "use gw-inject". */
static _Noreturn void
usage(void)
{
	fprintf(stderr,
	    "usage: %s [options] -u address | -b bpf id [data]\n"
	    "       %s -l [options] -u address | -b bpf\n"
	    "       %s -V\n",
	    progname, progname, progname);
	exit(EXIT_FAILURE);
}

static _Noreturn void
fail(const char *what, const char *arg)
{
	fprintf(stderr, "%s: %s: %s\n", progname, what, arg);
	exit(EXIT_FAILURE);
}

static unsigned long
parse_ulong(const char *s, int base, unsigned long max, const char *what)
{
	unsigned long v;
	char *end;

	errno = 0;
	v = strtoul(s, &end, base);
	if (errno != 0 || end == s || *end != '\0' || v > max)
		fail(what, s);
	return (v);
}

static uint64_t
parse_u64(const char *s)
{
	unsigned long long v;
	char *end;

	errno = 0;
	v = strtoull(s, &end, 16);
	if (errno != 0 || end == s || *end != '\0')
		fail("bad stream_id", s);
	return ((uint64_t)v);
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

/* Reads two hexadecimal digits per byte into f's data. */
static void
parse_data(const char *s, struct gw_frame *f)
{
	size_t n = strlen(s), i;
	int hi, lo;

	if (n % 2 != 0 || n / 2 > GW_MAX_DATA)
		fail("data must be pairs of hex digits, at most 64 bytes", s);
	for (i = 0; i < n / 2; i++) {
		hi = hex_digit(s[2 * i]);
		lo = hex_digit(s[2 * i + 1]);
		if (hi < 0 || lo < 0)
			fail("not hexadecimal", s);
		f->data[i] = (uint8_t)(hi << 4 | lo);
	}
	f->len = (uint8_t)(n / 2);
}

static void
parse_mac(const char *s, uint8_t *mac)
{
	unsigned b[CONF_MAC_LEN];
	char extra;
	int i;

	if (sscanf(s, "%x:%x:%x:%x:%x:%x%c", &b[0], &b[1], &b[2], &b[3], &b[4],
		&b[5], &extra) != CONF_MAC_LEN)
		fail("not a MAC address", s);
	for (i = 0; i < CONF_MAC_LEN; i++) {
		if (b[i] > 0xff)
			fail("not a MAC address", s);
		mac[i] = (uint8_t)b[i];
	}
}

/* Prints one received frame: identifier, [length], bytes, flags. */
static void
print_frame(void *arg, const struct gw_frame *f, bool from_self)
{
	unsigned i;

	(void)arg;
	if ((f->flags & GW_F_EFF) != 0)
		printf("%08lx", (unsigned long)f->id);
	else
		printf("%03lx", (unsigned long)f->id);
	printf(" [%u]", (unsigned)f->len);
	for (i = 0; i < f->len; i++)
		printf(" %02x", f->data[i]);
	if ((f->flags & GW_F_EFF) != 0)
		printf(" eff");
	if ((f->flags & GW_F_RTR) != 0)
		printf(" rtr");
	if ((f->flags & GW_F_FD) != 0)
		printf(" fd");
	if ((f->flags & GW_F_BRS) != 0)
		printf(" brs");
	if ((f->flags & GW_F_ESI) != 0)
		printf(" esi");
	if (from_self)
		printf(" (self)");
	printf("\n");
	fflush(stdout);
	received++;
}

/* Listens until count frames arrived (0 = for ever) or wait_ms passed. */
static int
listen_frames(struct gw_eth *e, unsigned long count, unsigned long wait_ms)
{
	struct timeval tv, *tvp;
	uint64_t end = 0, now;
	fd_set rset;
	int n;

	if (wait_ms != 0)
		end = gw_qnx_now_ms() + wait_ms;
	while (count == 0 || received < count) {
		tvp = NULL;
		if (wait_ms != 0) {
			now = gw_qnx_now_ms();
			if (now >= end)
				return (
				    count == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
			tv.tv_sec = (time_t)((end - now) / 1000);
			tv.tv_usec = (suseconds_t)((end - now) % 1000 * 1000);
			tvp = &tv;
		}
		FD_ZERO(&rset);
		FD_SET(e->fd, &rset);
		n = select(e->fd + 1, &rset, NULL, NULL, tvp);
		if (n == -1 && errno != EINTR) {
			fprintf(stderr, "%s: select: %s\n", progname,
			    strerror(errno));
			return (EXIT_FAILURE);
		}
		if (n > 0 && gw_eth_read(e, print_frame, NULL) != 0) {
			fprintf(stderr, "%s: read: %s\n", progname,
			    strerror(e->err));
			return (EXIT_FAILURE);
		}
	}
	return (EXIT_SUCCESS);
}

static void
sleep_ms(unsigned long ms)
{
	struct timespec ts;

	ts.tv_sec = (time_t)(ms / 1000);
	ts.tv_nsec = (long)(ms % 1000 * 1000000);
	while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
		;
}

int
main(int argc, char **argv)
{
	struct gw_eth_conf ec;
	struct gw_eth e;
	struct gw_frame f;
	const char *udp = NULL, *bpf = NULL, *ifname = "lan865x0";
	unsigned long count = 1, interval = DEFAULT_INTERVAL, wait_ms = 0, i;
	unsigned long port = ACF_UDP_PORT;
	uint64_t sid = DEFAULT_STREAM_ID;
	bool listening = false, count_set = false, bus_set = false;
	bool if_set = false;
	struct in_addr addr;
	int ch, error;

	memset(&ec, 0, sizeof(ec));
	memset(&f, 0, sizeof(f));
	ec.sock = "";
	ec.bus_id = DEFAULT_BUS_ID;
	memcpy(ec.dst, default_dst, sizeof(ec.dst));

	while (
	    (ch = getopt(argc, argv, "b:d:efi:k:ln:p:rsS:t:u:Vw:x:")) != -1) {
		switch (ch) {
		case 'b':
			bpf = optarg;
			break;
		case 'd':
			parse_mac(optarg, ec.dst);
			break;
		case 'e':
			f.flags |= GW_F_EFF;
			break;
		case 'f':
			f.flags |= GW_F_FD;
			break;
		case 'i':
			ifname = optarg;
			if_set = true;
			break;
		case 'k':
			ec.bus_id = (uint8_t)parse_ulong(optarg, 0,
			    ACF_CAN_BUS_ID_MASK, "bad can_bus_id");
			bus_set = true;
			break;
		case 'l':
			listening = true;
			break;
		case 'n':
			count = parse_ulong(optarg, 0, ULONG_MAX, "bad count");
			count_set = true;
			break;
		case 'p':
			port = parse_ulong(optarg, 0, UINT16_MAX, "bad port");
			break;
		case 'r':
			f.flags |= GW_F_RTR;
			break;
		case 's':
			f.flags |= GW_F_BRS;
			break;
		case 'S':
			ec.sock = optarg;
			break;
		case 't':
			interval = parse_ulong(optarg, 0, ULONG_MAX,
			    "bad interval");
			break;
		case 'u':
			udp = optarg;
			break;
		case 'V':
			printf("%s %s\n", progname, GW_VERSION);
			return (EXIT_SUCCESS);
		case 'w':
			wait_ms = parse_ulong(optarg, 0, ULONG_MAX, "bad wait");
			break;
		case 'x':
			sid = parse_u64(optarg);
			break;
		default:
			usage();
		}
	}
	argc -= optind;
	argv += optind;
	if ((udp == NULL) == (bpf == NULL))
		usage();
	if (listening ? argc != 0 : argc < 1 || argc > 2)
		usage();

	gw_qnx_log_open(progname, false, true);

	if (udp != NULL) {
		if (inet_pton(AF_INET, udp, &addr) != 1)
			fail("not an IPv4 address", udp);
		ec.l2 = false;
		ec.port = listening ? (uint16_t)port : 0;
		ec.peer_port = (uint16_t)port;
		if (listening)
			ec.bind = addr;
		else
			ec.peer = addr;
		/* The MAC address is only needed for the default stream_id. */
		ec.ifname = if_set ? ifname : "";
	} else {
		ec.l2 = true;
		ec.bpf = bpf;
		ec.ifname = ifname;
		ec.see_sent = listening;
	}
	ec.any_bus = listening && !bus_set;

	gw_eth_init(&e);
	if ((error = gw_eth_open(&e, &ec)) != 0)
		fail(udp != NULL ? "udp" : bpf, strerror(error));
	e.tx.stream_id = sid;

	if (listening)
		return (listen_frames(&e, count_set ? count : 0, wait_ms));

	if ((f.flags & GW_F_EFF) != 0)
		f.id = (uint32_t)parse_ulong(argv[0], 0, GW_EFF_MASK,
		    "bad 29-bit identifier");
	else
		f.id = (uint32_t)parse_ulong(argv[0], 0, GW_SFF_MASK,
		    "bad 11-bit identifier");
	if (argc == 2)
		parse_data(argv[1], &f);
	for (i = 0; i < count; i++) {
		if (i != 0)
			sleep_ms(interval);
		error = gw_eth_send(&e, &f);
		if (error == EINVAL)
			fail("not a valid CAN or CAN FD frame", argv[0]);
		if (error != 0)
			fail("send", strerror(error));
	}
	gw_eth_close(&e);
	return (EXIT_SUCCESS);
}
