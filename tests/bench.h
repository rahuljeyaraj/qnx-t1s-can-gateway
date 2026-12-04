/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * A fake two-bus bench for the gateway core: fake CAN, 10BASE-T1S and
 * local buses and a fake clock behind struct gw_env, driven by a small
 * script so that a scenario reads like the demo. One command per line,
 * "#" starts a comment:
 *
 *	at <ms> [<command>]	move the clock to <ms>, running every timer
 *				that falls due on the way, then run command
 *	advance <ms>		the same, relative to now
 *	<bus> <frame>		a frame arrives on bus (can, t1s, local)
 *	expect <bus> <frame>	the oldest frame sent on bus and not yet
 *				expected is this one, sent now
 *	none			no frame is waiting to be expected
 *	status <bus> <b0>	GW_STATUS went out on bus since the last
 *				status or nostatus check of that bus, and the
 *				last one had byte 0 = b0 (two hex digits)
 *	nostatus <bus>		no GW_STATUS went out on bus since then
 *	down|up|passive <bus>	the port reports a bus state
 *	count <name> <counter> <n>
 *				a counter of a bus or a route is n, for
 *				example "count stalk drop_down 1"
 *
 * A frame is [flags] <id> [bytes]: flags from eff, rtr, fd, brs, esi
 * and, for a frame that arrives, self (our own frame seen again); the id
 * in decimal or 0x hexadecimal; each byte as two hex digits:
 *
 *	at 120 t1s 0x120 02 07
 *	expect can fd brs 0x220 02 07
 *
 * The bench starts at time 0 with every bus up. GW_STATUS frames are kept
 * apart for the status checks, so expect and none see only routed frames.
 * At the end of the script, no routed frame may be left unexpected. A
 * send on a bus the bench has reported down fails the scenario.
 */

#ifndef BENCH_H
#define BENCH_H

#include <stdbool.h>

/*
 * Runs script under the configuration text conf, or the demo file
 * (DEMO_CONF) if conf is NULL. name labels failures. Returns true if
 * every command passed; reports each failure through the test harness.
 */
bool bench_run(const char *name, const char *conf, const char *script);
/* The same, with the configuration file at path. */
bool bench_run_file(const char *name, const char *path, const char *script);

#endif /* BENCH_H */
