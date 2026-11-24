/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * t1s-gateway: forwards CAN and CAN FD frames between a CAN bus and a
 * 10BASE-T1S bus by a routing table read from a configuration file.
 *
 * This version reads and checks the configuration file, then exits. It
 * opens no sockets and routes no frames.
 */

/*
 * The use message, read by usemsg at link time (see the Makefile); not
 * compiled.
 */
/* clang-format off */
#ifdef __USAGE
%C - CAN and CAN FD to 10BASE-T1S gateway

%C -c file
%C -v

Options:
 -c file  Read the configuration from file.
 -v       Print the version and exit.

Exit status: 0 on success, 1 on an error in the arguments or the
configuration file.
#endif
/* clang-format on */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "conf.h"
#include "version.h"

#ifndef GW_VERSION
#error "GW_VERSION is not defined; it is set in src/version.h"
#endif

    static const char *progname = "t1s-gateway";
/* Too large for the stack. */
static struct gw_conf conf;

/* Prints configuration errors and warnings, already "file:line: ...". */
static void
conf_msg(void *arg, enum gw_log level, const char *msg)
{
	(void)arg;
	(void)level;
	fprintf(stderr, "%s: %s\n", progname, msg);
}

/* The full text is in the use message: "use t1s-gateway". */
static _Noreturn void
usage(void)
{
	fprintf(stderr, "usage: %s -c file\n       %s -v\n", progname,
	    progname);
	exit(EXIT_FAILURE);
}

int
main(int argc, char **argv)
{
	const char *conf_path = NULL;
	int ch;

	while ((ch = getopt(argc, argv, "c:v")) != -1) {
		switch (ch) {
		case 'c':
			conf_path = optarg;
			break;
		case 'v':
			printf("%s %s\n", progname, GW_VERSION);
			return (EXIT_SUCCESS);
		default:
			usage();
		}
	}
	if (optind != argc || conf_path == NULL)
		usage();

	/*
	 * Fail at start-up on a file that cannot be read or has an error, so
	 * that a service manager reports the error instead of restarting the
	 * gateway.
	 */
	if (conf_load(&conf, conf_path, conf_msg, NULL) != 0)
		return (EXIT_FAILURE);

	return (EXIT_SUCCESS);
}
