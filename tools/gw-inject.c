/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * gw-inject: a test tool that plays the 10BASE-T1S side of the gateway,
 * sending and receiving IEEE 1722 ACF CAN messages.
 *
 * This version only prints its version. It sends and receives nothing.
 */

/*
 * The use message, read by usemsg at link time (see the Makefile); not
 * compiled.
 */
/* clang-format off */
#ifdef __USAGE
%C - send and receive IEEE 1722 ACF CAN messages (test tool)

%C -v

Options:
 -v       Print the version and exit.
#endif
/* clang-format on */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "version.h"

#ifndef GW_VERSION
#error "GW_VERSION is not defined; it is set in src/version.h"
#endif

	    static const char *progname = "gw-inject";

/* The full text is in the use message: "use gw-inject". */
static _Noreturn void
usage(void)
{
	fprintf(stderr, "usage: %s -v\n", progname);
	exit(EXIT_FAILURE);
}

int
main(int argc, char **argv)
{
	int ch;

	while ((ch = getopt(argc, argv, "v")) != -1) {
		switch (ch) {
		case 'v':
			printf("%s %s\n", progname, GW_VERSION);
			return (EXIT_SUCCESS);
		default:
			usage();
		}
	}
	usage();
}
