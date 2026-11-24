/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Platform services for the QNX ports, the gateway process and the test
 * tool. See gw_qnx.h.
 *
 * QNX only.
 */

#include <sys/slog2.h>
#include <sys/socket.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "conf.h"
#include "gw_qnx.h"

#define MSG_MAX 512
/* The slog2 buffer size, in 4 KiB pages. */
#define SLOG2_PAGES 4

/*
 * Returns the time of a monotonic clock in milliseconds. It never goes
 * back, even if the time of day is set.
 */
uint64_t
gw_qnx_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000);
}

/* The log. */
static const char *log_name = "t1s-gateway";
static slog2_buffer_t log_buf;
static bool log_slog2;
static bool log_verbose;
static enum gw_log log_max = GW_LOG_INFO;

static const uint8_t slog2_severity[] = {
	[GW_LOG_ERROR] = SLOG2_ERROR,
	[GW_LOG_WARN] = SLOG2_WARNING,
	[GW_LOG_INFO] = SLOG2_INFO,
	[GW_LOG_DEBUG] = SLOG2_DEBUG1,
};

/*
 * Starts the log. name prefixes messages on stderr and, with use_slog2,
 * names the slog2 buffer set, which slog2info lists with each "-" as "_"
 * ("slog2info -b t1s_gateway"). Messages go to slog2; errors and warnings
 * also go to stderr, and every message does if verbose is set or slog2 is
 * not used. Called once at start-up; before that, messages go to stderr.
 */
void
gw_qnx_log_open(const char *name, bool use_slog2, bool verbose)
{
	slog2_buffer_set_config_t cfg;

	log_name = name;
	log_verbose = verbose;
	if (!use_slog2)
		return;
	memset(&cfg, 0, sizeof(cfg));
	cfg.buffer_set_name = name;
	cfg.num_buffers = 1;
	/* The callers filter by level; slog2 keeps whatever it gets. */
	cfg.verbosity_level = SLOG2_DEBUG1;
	cfg.buffer_config[0].buffer_name = "main";
	cfg.buffer_config[0].num_pages = SLOG2_PAGES;
	if (slog2_register(&cfg, &log_buf, 0) != 0) {
		fprintf(stderr, "%s: slog2_register: %s; logging to stderr\n",
		    name, strerror(errno));
		return;
	}
	log_slog2 = true;
}

/* Sets the lowest level gw_qnx_logf() writes, from the configuration. */
void
gw_qnx_log_level(enum gw_log level)
{
	log_max = level;
}

/*
 * Writes one message that has already been filtered by level. This is
 * the core's struct gw_env log function and the configuration parser's
 * message callback; arg is unused.
 */
void
gw_qnx_log(void *arg, enum gw_log level, const char *msg)
{
	(void)arg;
	if ((unsigned)level > GW_LOG_DEBUG)
		level = GW_LOG_DEBUG;
	if (log_slog2)
		slog2c(log_buf, 0, slog2_severity[level], msg);
	if (!log_slog2 || log_verbose || level <= GW_LOG_WARN)
		fprintf(stderr, "%s: %s\n", log_name, msg);
}

/* Formats and writes one message from a port or the process, by level. */
void
gw_qnx_logf(enum gw_log level, const char *fmt, ...)
{
	char msg[MSG_MAX];
	va_list ap;

	if (level > log_max)
		return;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	gw_qnx_log(NULL, level, msg);
}

/*
 * io-sock instance selection. A QNX process reaches an io-sock instance
 * other than the default one through the SOCK environment variable, which
 * names the instance's path prefix (io-sock -o prefix=...). socket() and
 * getifaddrs() read it at each call, so setting it around one call puts
 * that socket in, or reads the interfaces of, the chosen instance; the
 * descriptor stays in its instance afterwards.
 */
static char *sock_saved;
static bool sock_had;
static bool sock_set;

/*
 * Makes the socket calls that follow use the io-sock instance at prefix,
 * until gw_qnx_sock_leave(). An empty prefix keeps the instance the
 * process was started with. Returns 0 or an errno value.
 */
int
gw_qnx_sock_enter(const char *prefix)
{
	const char *old;
	int error;

	sock_set = false;
	if (prefix == NULL || prefix[0] == '\0')
		return (0);
	old = getenv("SOCK");
	sock_had = old != NULL;
	if (sock_had) {
		sock_saved = strdup(old);
		if (sock_saved == NULL)
			return (ENOMEM);
	}
	if (setenv("SOCK", prefix, 1) != 0) {
		error = errno;
		free(sock_saved);
		sock_saved = NULL;
		return (error);
	}
	sock_set = true;
	return (0);
}

/* Puts SOCK back as it was before gw_qnx_sock_enter(). */
void
gw_qnx_sock_leave(void)
{
	if (!sock_set)
		return;
	if (sock_had)
		setenv("SOCK", sock_saved, 1);
	else
		unsetenv("SOCK");
	free(sock_saved);
	sock_saved = NULL;
	sock_set = false;
}

/*
 * Creates a socket in the io-sock instance at prefix ("" for the one the
 * process was started with). Returns the descriptor, or -1 with errno
 * set.
 */
int
gw_qnx_socket(const char *prefix, int domain, int type, int protocol)
{
	int error, s;

	error = gw_qnx_sock_enter(prefix);
	if (error != 0) {
		errno = error;
		return (-1);
	}
	s = socket(domain, type, protocol);
	error = errno;
	gw_qnx_sock_leave();
	errno = error;
	return (s);
}

/* Makes fd non-blocking. Returns 0 or an errno value. */
int
gw_qnx_nonblock(int fd)
{
	int flags;

	flags = fcntl(fd, F_GETFL);
	if (flags == -1 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1)
		return (errno);
	return (0);
}

/*
 * Signals. The handler only writes the signal number into a pipe, which
 * the event loop watches with the other descriptors, so that all the work
 * a signal causes runs in the loop and not in the handler.
 */
static int sig_pipe[2] = { -1, -1 };

static void
sig_handler(int sig)
{
	int saved = errno;
	unsigned char b = (unsigned char)sig;

	/* If the pipe is full, a signal of each kind is already pending. */
	(void)write(sig_pipe[1], &b, 1);
	errno = saved;
}

/*
 * Delivers SIGTERM, SIGINT and SIGHUP through the pipe and ignores
 * SIGPIPE, so a write to a closed socket returns EPIPE instead of ending
 * the process. Called once at start-up. Returns 0 or an errno value.
 */
int
gw_qnx_signals_init(void)
{
	static const int sigs[] = { SIGTERM, SIGINT, SIGHUP };
	struct sigaction sa;
	unsigned i;
	int error;

	if (pipe(sig_pipe) != 0)
		return (errno);
	if ((error = gw_qnx_nonblock(sig_pipe[0])) != 0 ||
	    (error = gw_qnx_nonblock(sig_pipe[1])) != 0)
		return (error);
	memset(&sa, 0, sizeof(sa));
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = sig_handler;
	for (i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
		if (sigaction(sigs[i], &sa, NULL) != 0)
			return (errno);
	sa.sa_handler = SIG_IGN;
	if (sigaction(SIGPIPE, &sa, NULL) != 0)
		return (errno);
	return (0);
}

/* Returns the descriptor the event loop watches for signals. */
int
gw_qnx_signal_fd(void)
{
	return (sig_pipe[0]);
}

/*
 * Returns the next signal that arrived, or 0 if none is pending. Called
 * from the event loop when the signal descriptor is readable.
 */
int
gw_qnx_signal_next(void)
{
	unsigned char b;

	if (read(sig_pipe[0], &b, 1) != 1)
		return (0);
	return (b);
}
