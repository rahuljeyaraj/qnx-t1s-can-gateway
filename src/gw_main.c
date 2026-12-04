/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * t1s-gateway: forwards CAN and CAN FD frames between a CAN bus and a
 * 10BASE-T1S bus by a routing table read from a configuration file.
 *
 * The event loop is one select() loop over the CAN socket, the 10BASE-T1S
 * descriptor and the signal pipe. Its timeout is the next timer of the
 * gateway core, the next try to reopen a port or the next health check. A
 * port that fails, on a read, a write or a health check, is closed and
 * its bus reported down; the loop tries to open it again every "reopen"
 * milliseconds and never exits because of a bus. Every frame a bus
 * delivers also goes into the frame ring.
 *
 * Without app_channel, the main thread runs the event loop. With it, the
 * main thread receives on the app channel (gw_chan.h), and a second
 * thread runs the event loop and gets the signals. Only the event loop
 * opens and closes the ports. Both threads use the core, the ports and
 * the ring only with the mutex "lock" held; the event loop lets go of it
 * while it waits in select().
 */

/*
 * The use message, read by usemsg at link time (see the Makefile); not
 * compiled.
 */
/* clang-format off */
#ifdef __USAGE
%C - CAN and CAN FD to 10BASE-T1S gateway

%C [-v] -c file
%C -n -c file
%C -V

Options:
 -c file  Read the configuration from file.
 -n       Check the configuration, print it as the gateway reads it,
          and exit.
 -v       Verbose: write every log message to stderr as well as to
          slog2 (slog2info -b t1s_gateway).
 -V       Print the version and exit.

Signals: SIGTERM and SIGINT stop the gateway, which logs its counters.
SIGHUP reads the configuration file again; if it has an error, the
gateway logs it and keeps the configuration it has.

With app_channel in the file, local processes reach the buses through
a channel of that name (name_open()).

Exit status: 0 after SIGTERM or SIGINT, or for a good file with -n; 1
on an error in the arguments or the configuration file, or if the name
of the app channel cannot be attached.
#endif
/* clang-format on */

#include <sys/select.h>
#include <sys/time.h>

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "conf.h"
#include "gw.h"
#include "gw_can.h"
#include "gw_chan.h"
#include "gw_eth.h"
#include "gw_frame.h"
#include "gw_qnx.h"
#include "ring.h"
#include "route.h"
#include "version.h"

#ifndef GW_VERSION
#error "GW_VERSION is not defined; it is set in src/version.h"
#endif

    static const char *progname = "t1s-gateway";

/*
 * Two configurations, too large for the stack: the one in use, and the
 * one a reload reads into, which replaces it only if the file is good.
 */
static struct gw_conf confs[2];
static unsigned cur;

static struct gw gw;
static struct gw_env env;
static struct gw_can can;
static struct gw_eth eth;
static struct gw_local local;

/* Guards gw, can, eth, local, ring and chan between the two threads. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct ring ring;
static struct gw_chan chan;
static bool chan_on;

/* When closed ports are next tried; 0 = at once. */
static uint64_t next_open_ms;
/* When the open ports are next checked. */
static uint64_t next_check_ms;
/* The last open error logged for each port, so a run is logged once. */
static int open_err[GW_BUS_N];

static const char *const log_names[] = {
	[GW_LOG_ERROR] = "error",
	[GW_LOG_WARN] = "warn",
	[GW_LOG_INFO] = "info",
	[GW_LOG_DEBUG] = "debug",
};

/* The core's send function: one frame to one bus. */
static int
env_send(void *arg, enum gw_bus bus, const struct gw_frame *f)
{
	(void)arg;
	switch (bus) {
	case GW_BUS_CAN:
		return (gw_can_send(&can, f));
	case GW_BUS_T1S:
		return (gw_eth_send(&eth, f));
	case GW_BUS_LOCAL:
		return (gw_local_send(&local, f, eth.tx.stream_id));
	default:
		return (EINVAL);
	}
}

static uint64_t
env_now(void *arg)
{
	(void)arg;
	return (gw_qnx_now_ms());
}

/* The 10BASE-T1S port's settings from the configuration. */
static void
eth_conf(const struct gw_conf *c, struct gw_eth_conf *ec)
{
	memset(ec, 0, sizeof(*ec));
	ec->l2 = c->t1s_mode == CONF_T1S_L2;
	ec->ifname = c->t1s_if;
	ec->bpf = c->t1s_bpf;
	ec->sock = c->t1s_sock;
	memcpy(ec->dst, c->t1s_dst, sizeof(ec->dst));
	if (c->has_t1s_peer)
		memcpy(&ec->peer.s_addr, c->t1s_peer, sizeof(c->t1s_peer));
	ec->peer_port = ACF_UDP_PORT;
	ec->port = ACF_UDP_PORT;
	ec->stream_index = c->stream_index;
	ec->bus_id = c->bus_id;
}

/* Whether the port of bus is open. */
static bool
port_is_open(enum gw_bus bus)
{
	switch (bus) {
	case GW_BUS_CAN:
		return (can.fd != -1);
	case GW_BUS_T1S:
		return (eth.fd != -1);
	default:
		return (local.fd != -1);
	}
}

/* Whether the configuration asks for the port of bus. */
static bool
port_wanted(const struct gw_conf *c, enum gw_bus bus)
{
	return (bus != GW_BUS_LOCAL || c->local_port != 0);
}

/* The interface a port's log messages name. */
static const char *
port_name(const struct gw_conf *c, enum gw_bus bus)
{
	switch (bus) {
	case GW_BUS_CAN:
		return (c->can_if);
	case GW_BUS_T1S:
		return (c->t1s_mode == CONF_T1S_L2 ? c->t1s_if : "udp");
	default:
		return ("udp");
	}
}

/* Tries to open the port of bus. Logs a failure once per error. */
static void
port_open(const struct gw_conf *c, enum gw_bus bus)
{
	struct gw_eth_conf ec;
	int error;

	switch (bus) {
	case GW_BUS_CAN:
		error = gw_can_open(&can, c->can_if, c->can_sock);
		break;
	case GW_BUS_T1S:
		eth_conf(c, &ec);
		error = gw_eth_open(&eth, &ec);
		break;
	default:
		error = gw_local_open(&local, c->local_port, c->bus_id);
		break;
	}
	if (error == 0) {
		gw_qnx_logf(GW_LOG_INFO, "%s: %s: open", conf_bus_name(bus),
		    port_name(c, bus));
		if (bus == GW_BUS_T1S && c->t1s_mode == CONF_T1S_L2 &&
		    !eth.dir_in)
			gw_qnx_logf(GW_LOG_INFO,
			    "t1s: BIOCSDIRECTION not taken; "
			    "own frames are recognised by address");
	} else if (error != open_err[bus])
		gw_qnx_logf(GW_LOG_WARN,
		    "%s: %s: cannot open: %s; trying every %lu ms",
		    conf_bus_name(bus), port_name(c, bus), strerror(error),
		    (unsigned long)c->reopen_ms);
	open_err[bus] = error;
}

/* Tries to open every closed port, if it is time. */
static void
ports_open(const struct gw_conf *c, uint64_t now)
{
	bool closed = false;
	int bus;

	if (now < next_open_ms)
		return;
	for (bus = 0; bus < GW_BUS_N; bus++) {
		if (!port_wanted(c, (enum gw_bus)bus) ||
		    port_is_open((enum gw_bus)bus))
			continue;
		port_open(c, (enum gw_bus)bus);
		if (!port_is_open((enum gw_bus)bus))
			closed = true;
	}
	next_open_ms = closed ? now + c->reopen_ms : UINT64_MAX;
}

/*
 * Checks the open ports, if it is time: a quiet bus gives no read or
 * write that would fail, so an interface taken down or an io-sock
 * instance that died would otherwise go unnoticed. A port that fails the
 * check has its error set, and ports_settle() closes it.
 */
static void
ports_check(const struct gw_conf *c, uint64_t now)
{
	if (now < next_check_ms)
		return;
	gw_can_check(&can);
	gw_eth_check(&eth);
	next_check_ms = now + c->reopen_ms;
}

/*
 * Closes each port that reported a fatal error, then tells the core the
 * state of every bus. Called after anything that may have changed a
 * port: a read, a tick (whose sends may fail), an open. The core is told
 * only here, never from inside its own send function.
 */
static void
ports_settle(const struct gw_conf *c)
{
	if (can.err != 0) {
		gw_qnx_logf(GW_LOG_WARN, "can: %s: %s; closing", can.ifname,
		    strerror(can.err));
		gw_can_close(&can);
		open_err[GW_BUS_CAN] = 0;
		next_open_ms = gw_qnx_now_ms() + c->reopen_ms;
	}
	if (eth.err != 0) {
		gw_qnx_logf(GW_LOG_WARN, "t1s: %s: %s; closing",
		    port_name(c, GW_BUS_T1S), strerror(eth.err));
		gw_eth_close(&eth);
		open_err[GW_BUS_T1S] = 0;
		next_open_ms = gw_qnx_now_ms() + c->reopen_ms;
	}
	gw_bus_state(&gw, GW_BUS_CAN, can.fd == -1 ? GW_STATE_DOWN : can.state);
	gw_bus_state(&gw, GW_BUS_T1S,
	    eth.fd == -1 ? GW_STATE_DOWN : GW_STATE_UP);
	gw_bus_state(&gw, GW_BUS_LOCAL,
	    local.fd == -1 ? GW_STATE_DOWN : GW_STATE_UP);
}

/* Logs every counter: the core's, the ports' and the app channel's. */
static void
dump_all(void)
{
	gw_dump(&gw);
	gw_can_dump(&can);
	gw_eth_dump(&eth);
	if (local.port != 0)
		gw_local_dump(&local);
	if (chan_on) {
		gw_qnx_logf(GW_LOG_INFO, "ring: last %lu",
		    (unsigned long)ring.last);
		gw_chan_dump(&chan);
	}
}

/* The port settings differ between two configurations. */
static bool
can_changed(const struct gw_conf *a, const struct gw_conf *b)
{
	return (strcmp(a->can_if, b->can_if) != 0 ||
	    strcmp(a->can_sock, b->can_sock) != 0);
}

static bool
t1s_changed(const struct gw_conf *a, const struct gw_conf *b)
{
	return (strcmp(a->t1s_if, b->t1s_if) != 0 ||
	    a->t1s_mode != b->t1s_mode || strcmp(a->t1s_bpf, b->t1s_bpf) != 0 ||
	    memcmp(a->t1s_dst, b->t1s_dst, sizeof(a->t1s_dst)) != 0 ||
	    a->has_t1s_peer != b->has_t1s_peer ||
	    memcmp(a->t1s_peer, b->t1s_peer, sizeof(a->t1s_peer)) != 0 ||
	    strcmp(a->t1s_sock, b->t1s_sock) != 0 || a->bus_id != b->bus_id ||
	    a->stream_index != b->stream_index);
}

/*
 * SIGHUP: reads the file again. Only a file without errors replaces the
 * configuration; the routes then start afresh, with new counters, and
 * the ports whose settings changed are reopened. The counters of the old
 * configuration are logged first.
 */
static void
reload(const char *path)
{
	struct gw_conf *old = &confs[cur], *new = &confs[cur ^ 1];

	gw_qnx_logf(GW_LOG_INFO, "reading %s again", path);
	if (conf_load(new, path, gw_qnx_log, NULL) != 0) {
		gw_qnx_logf(GW_LOG_ERROR,
		    "%s not used; the configuration stays as it was", path);
		return;
	}
	dump_all();
	if (can_changed(old, new))
		gw_can_close(&can);
	if (t1s_changed(old, new))
		gw_eth_close(&eth);
	if (old->local_port != new->local_port || old->bus_id != new->bus_id)
		gw_local_close(&local);
	/* Clients hold connections to the channel; it stays as it is. */
	if (strcmp(old->app_channel, new->app_channel) != 0)
		gw_qnx_logf(GW_LOG_WARN,
		    "app_channel changes when the gateway starts again");
	cur ^= 1;
	gw_qnx_log_level(new->log_level);
	gw_init(&gw, new, &env);
	memset(open_err, 0, sizeof(open_err));
	next_open_ms = 0;
	gw_qnx_logf(GW_LOG_INFO, "%s: %u routes", path, new->nroutes);
}

/*
 * select() failed with EBADF: an io-sock instance went away under one of
 * our descriptors. The health checks mark each port whose descriptor no
 * longer works.
 */
static void
find_dead(void)
{
	gw_can_check(&can);
	gw_eth_check(&eth);
	/* Nothing found: close both rather than fail select() for ever. */
	if (can.err == 0 && eth.err == 0) {
		if (can.fd != -1)
			can.err = EBADF;
		if (eth.fd != -1)
			eth.err = EBADF;
	}
}

/* Our own frames, seen again on 10BASE-T1S, stay out of the ring. */
static void
can_rx(void *arg, const struct gw_frame *f, bool from_self)
{
	(void)arg;
	if (!from_self)
		ring_push(&ring, GW_BUS_CAN, f);
	gw_input(&gw, GW_BUS_CAN, f, from_self);
}

static void
t1s_rx(void *arg, const struct gw_frame *f, bool from_self)
{
	(void)arg;
	if (!from_self)
		ring_push(&ring, GW_BUS_T1S, f);
	gw_input(&gw, GW_BUS_T1S, f, from_self);
}

/*
 * Runs until SIGTERM or SIGINT. Each pass opens what is closed and due,
 * runs the core's timers, tells the app channel what is new, waits for a
 * descriptor or the next deadline, and handles what woke it. The lock is
 * held except in select(); the descriptors stay valid there, as only
 * this thread closes them.
 */
static void
run(const char *path)
{
	struct timeval tv, *tvp;
	uint64_t deadline, now, wait;
	fd_set rset;
	int maxfd, n, sig, sigfd = gw_qnx_signal_fd();

	pthread_mutex_lock(&lock);
	for (;;) {
		now = gw_qnx_now_ms();
		ports_open(&confs[cur], now);
		ports_check(&confs[cur], now);
		ports_settle(&confs[cur]);
		gw_tick(&gw);
		ports_settle(&confs[cur]);

		deadline = gw_next_deadline_ms(&gw);
		if (next_open_ms < deadline)
			deadline = next_open_ms;
		if (next_check_ms < deadline)
			deadline = next_check_ms;
		now = gw_qnx_now_ms();
		tvp = NULL;
		if (deadline != UINT64_MAX) {
			wait = deadline > now ? deadline - now : 0;
			tv.tv_sec = (time_t)(wait / 1000);
			tv.tv_usec = (suseconds_t)(wait % 1000 * 1000);
			tvp = &tv;
		}

		FD_ZERO(&rset);
		FD_SET(sigfd, &rset);
		maxfd = sigfd;
		if (can.fd != -1) {
			FD_SET(can.fd, &rset);
			if (can.fd > maxfd)
				maxfd = can.fd;
		}
		if (eth.fd != -1) {
			FD_SET(eth.fd, &rset);
			if (eth.fd > maxfd)
				maxfd = eth.fd;
		}

		if (chan_on)
			gw_chan_poke(&chan);
		pthread_mutex_unlock(&lock);
		n = select(maxfd + 1, &rset, NULL, NULL, tvp);
		pthread_mutex_lock(&lock);
		if (n == -1) {
			if (errno == EBADF) {
				gw_qnx_logf(GW_LOG_WARN,
				    "select: a descriptor went away");
				find_dead();
			} else if (errno != EINTR)
				gw_qnx_logf(GW_LOG_ERROR, "select: %s",
				    strerror(errno));
			continue;
		}
		if (n == 0)
			continue;

		if (FD_ISSET(sigfd, &rset)) {
			while ((sig = gw_qnx_signal_next()) != 0) {
				if (sig == SIGHUP) {
					reload(path);
					continue;
				}
				gw_qnx_logf(GW_LOG_INFO,
				    "stopping on signal %d", sig);
				pthread_mutex_unlock(&lock);
				return;
			}
		}
		/* A reload may have closed a port since select(). */
		if (can.fd != -1 && FD_ISSET(can.fd, &rset)) {
			gw_can_read(&can, can_rx, NULL);
			ports_settle(&confs[cur]);
		}
		if (eth.fd != -1 && FD_ISSET(eth.fd, &rset)) {
			gw_eth_read(&eth, t1s_rx, NULL);
			ports_settle(&confs[cur]);
		}
	}
}

/* Prints an identifier match: the mask only when it is not exact. */
static void
print_match(FILE *fp, const struct gw_route *r)
{
	uint32_t full = r->eff ? GW_EFF_MASK : GW_SFF_MASK;

	fprintf(fp, "0x%lx", (unsigned long)r->match_id);
	if (r->mask != full)
		fprintf(fp, "/0x%lx", (unsigned long)r->mask);
	if (r->eff)
		fprintf(fp, " eff");
}

/*
 * -n: prints the configuration as the gateway understood it, defaults
 * included, in the file's own syntax.
 */
static void
print_conf(FILE *fp, const struct gw_conf *c)
{
	const struct gw_route *r;
	unsigned i, j;
	int bus;

	fprintf(fp, "can\t\t%s\n", c->can_if);
	fprintf(fp, "can_sock\t\"%s\"\n", c->can_sock);
	fprintf(fp, "t1s\t\t%s\n", c->t1s_if);
	fprintf(fp, "t1s_mode\t%s\n",
	    c->t1s_mode == CONF_T1S_L2 ? "l2" : "udp");
	fprintf(fp, "t1s_bpf\t\t%s\n", c->t1s_bpf);
	fprintf(fp, "t1s_dst\t\t%02x:%02x:%02x:%02x:%02x:%02x\n", c->t1s_dst[0],
	    c->t1s_dst[1], c->t1s_dst[2], c->t1s_dst[3], c->t1s_dst[4],
	    c->t1s_dst[5]);
	if (c->has_t1s_peer)
		fprintf(fp, "t1s_peer\t%u.%u.%u.%u\n", c->t1s_peer[0],
		    c->t1s_peer[1], c->t1s_peer[2], c->t1s_peer[3]);
	fprintf(fp, "t1s_sock\t\"%s\"\n", c->t1s_sock);
	fprintf(fp, "bus_id\t\t%u\n", (unsigned)c->bus_id);
	fprintf(fp, "stream_index\t%u\n", (unsigned)c->stream_index);
	fprintf(fp, "local_port\t%u\n", (unsigned)c->local_port);
	fprintf(fp, "app_channel\t%s\n",
	    c->app_channel[0] != '\0' ? c->app_channel : "\"\"");
	fprintf(fp, "status_interval\t%lu\n",
	    (unsigned long)c->status_interval_ms);
	fprintf(fp, "reopen\t\t%lu\n", (unsigned long)c->reopen_ms);
	fprintf(fp, "log\t\t%s\n", log_names[c->log_level]);

	for (i = 0; i < c->nroutes; i++) {
		r = &c->routes[i];
		fprintf(fp, "\nroute %s\n\tfrom\t\t%s ", r->name,
		    conf_bus_name(r->from));
		print_match(fp, r);
		fprintf(fp, "\n\tto\t\t");
		for (bus = 0, j = 0; bus < GW_BUS_N; bus++)
			if ((r->to & ROUTE_TO(bus)) != 0)
				fprintf(fp, "%s%s", j++ == 0 ? "" : " ",
				    conf_bus_name((enum gw_bus)bus));
		fprintf(fp, "\n");
		if (r->out_id != ROUTE_KEEP)
			fprintf(fp, "\tid\t\t0x%lx\n",
			    (unsigned long)r->out_id);
		if (r->out_fd != ROUTE_KEEP)
			fprintf(fp, "\tfd\t\t%d\n", r->out_fd);
		if (r->out_brs != ROUTE_KEEP)
			fprintf(fp, "\tbrs\t\t%d\n", r->out_brs);
		if (r->map_n != 0) {
			fprintf(fp, "\tmap\t\t%u", (unsigned)r->map_byte);
			for (j = 0; j < r->map_n; j++)
				fprintf(fp, " %u:%u", (unsigned)r->map_from[j],
				    (unsigned)r->map_to[j]);
			fprintf(fp, "\n");
		}
		if (r->min_interval_ms != 0)
			fprintf(fp, "\tmin_interval\t%lu\n",
			    (unsigned long)r->min_interval_ms);
		if (r->timeout_ms != 0) {
			fprintf(fp, "\ttimeout\t\t%lu",
			    (unsigned long)r->timeout_ms);
			for (j = 0; j < r->timeout_frame.len; j++)
				fprintf(fp, " %02x", r->timeout_frame.data[j]);
			fprintf(fp, "\n");
		}
		fprintf(fp, "end\n");
	}
}

/* After the event loop: logs the counters and closes the ports. */
static void
finish(void)
{
	pthread_mutex_lock(&lock);
	dump_all();
	gw_can_close(&can);
	gw_eth_close(&eth);
	gw_local_close(&local);
	pthread_mutex_unlock(&lock);
}

/* The event loop's thread, when the main thread serves the channel. */
static void *
loop_main(void *arg)
{
	sigset_t set;

	pthread_setname_np(pthread_self(), "event loop");
	/* The main thread blocks the signals; this thread takes them. */
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGHUP);
	pthread_sigmask(SIG_UNBLOCK, &set, NULL);

	run(arg);
	finish();
	gw_chan_stop(&chan);
	return (NULL);
}

/*
 * Attaches the app channel's name, starts the event loop in a second
 * thread and receives on the channel in this one, the main thread, until
 * the event loop stops. Returns the exit status.
 */
static int
run_with_channel(const char *path, const char *name)
{
	pthread_t loop;
	sigset_t set;
	int error;

	error = gw_chan_open(&chan, name, &lock, &gw, &ring);
	if (error != 0) {
		gw_qnx_logf(GW_LOG_ERROR, "app channel %s: name_attach: %s",
		    name, strerror(error));
		return (EXIT_FAILURE);
	}
	chan_on = true;

	/* The event loop's thread inherits this mask and clears it. */
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGHUP);
	pthread_sigmask(SIG_BLOCK, &set, NULL);
	error = pthread_create(&loop, NULL, loop_main, (void *)path);
	if (error != 0) {
		gw_qnx_logf(GW_LOG_ERROR, "event loop thread: %s",
		    strerror(error));
		gw_chan_close(&chan);
		return (EXIT_FAILURE);
	}
	pthread_setname_np(pthread_self(), "app channel");

	error = gw_chan_run(&chan);
	if (error != 0) {
		/* Stop, so that a service manager starts the gateway again. */
		kill(getpid(), SIGTERM);
	}
	pthread_join(loop, NULL);
	gw_chan_close(&chan);
	return (error == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
}

/* The full text is in the use message: "use t1s-gateway". */
static _Noreturn void
usage(void)
{
	fprintf(stderr,
	    "usage: %s [-v] -c file\n       %s -n -c file\n       %s -V\n",
	    progname, progname, progname);
	exit(EXIT_FAILURE);
}

int
main(int argc, char **argv)
{
	const char *conf_path = NULL;
	bool dry_run = false, verbose = false;
	int ch, error;

	while ((ch = getopt(argc, argv, "c:nvV")) != -1) {
		switch (ch) {
		case 'c':
			conf_path = optarg;
			break;
		case 'n':
			dry_run = true;
			break;
		case 'v':
			verbose = true;
			break;
		case 'V':
			printf("%s %s\n", progname, GW_VERSION);
			return (EXIT_SUCCESS);
		default:
			usage();
		}
	}
	if (optind != argc || conf_path == NULL)
		usage();

	gw_qnx_log_open(progname, !dry_run, verbose);

	/*
	 * Fail at start-up on a file that cannot be read or has an error, so
	 * that a service manager reports the error instead of restarting the
	 * gateway.
	 */
	if (conf_load(&confs[cur], conf_path, gw_qnx_log, NULL) != 0)
		return (EXIT_FAILURE);
	if (dry_run) {
		print_conf(stdout, &confs[cur]);
		return (EXIT_SUCCESS);
	}
	gw_qnx_log_level(confs[cur].log_level);

	if ((error = gw_qnx_signals_init()) != 0) {
		gw_qnx_logf(GW_LOG_ERROR, "signals: %s", strerror(error));
		return (EXIT_FAILURE);
	}
	env.send = env_send;
	env.now_ms = env_now;
	env.log = gw_qnx_log;
	gw_can_init(&can);
	gw_eth_init(&eth);
	gw_local_init(&local);
	gw_init(&gw, &confs[cur], &env);
	ring_init(&ring);
	gw_qnx_logf(GW_LOG_INFO, "%s %s: %s: %u routes", progname, GW_VERSION,
	    conf_path, confs[cur].nroutes);

	if (confs[cur].app_channel[0] == '\0') {
		run(conf_path);
		finish();
		return (EXIT_SUCCESS);
	}
	return (run_with_channel(conf_path, confs[cur].app_channel));
}
