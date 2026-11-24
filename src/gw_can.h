/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The CAN port: a SocketCAN raw socket on one CAN interface, in the
 * io-sock instance that runs QNX's SocketCAN module.
 *
 * The port never closes its socket on its own. A read or write error that
 * means the socket or the interface is gone is stored in err, and the
 * event loop closes the port and tries to open it again later. The event
 * loop also calls gw_can_check() now and then, which finds an interface
 * that went down or an io-sock instance that went away while the bus was
 * quiet.
 *
 * QNX only. This header does not include hw/socketcan.h; only gw_can.c
 * does.
 */

#ifndef GW_CAN_H
#define GW_CAN_H

#include <stdint.h>

#include "conf.h"
#include "gw.h"
#include "gw_frame.h"
#include "gw_qnx.h"

struct gw_can_stats {
	uint32_t rx;	 /* frames read and passed on */
	uint32_t rx_err; /* error frames read */
	uint32_t rx_bad; /* frames of a length or format not understood */
	uint32_t tx;	 /* frames written */
	uint32_t tx_err; /* writes that failed */
};

struct gw_can {
	int fd; /* -1 when closed */
	char ifname[CONF_IFNAME_MAX];
	int ifindex;	     /* of ifname, while open */
	enum gw_state state; /* from the error frames, while open */
	int err;	     /* a fatal read or write error, or 0 */
	uint8_t ctrl;	     /* the last controller status logged */
	struct gw_can_stats st;
};

void gw_can_init(struct gw_can *c);
int gw_can_open(struct gw_can *c, const char *ifname, const char *sock);
void gw_can_close(struct gw_can *c);
int gw_can_check(struct gw_can *c);
int gw_can_read(struct gw_can *c, gw_rx_cb_t *cb, void *arg);
int gw_can_send(struct gw_can *c, const struct gw_frame *f);
void gw_can_dump(const struct gw_can *c);

#endif /* GW_CAN_H */
