/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The frame the gateway core routes, and the buses it routes between.
 *
 * The core, the routing table and the IEEE 1722 codec use this type, not
 * SocketCAN's struct can_frame, so that they need no QNX header and build
 * on any host. Only the CAN port converts between the two.
 *
 * Portable C99: standard headers only.
 */

#ifndef GW_FRAME_H
#define GW_FRAME_H

#include <stdint.h>

/* The longest CAN FD payload, in bytes (ISO 11898-1:2015, DLC 15). */
#define GW_MAX_DATA 64
/* The longest classic CAN payload, in bytes. */
#define GW_MAX_DATA_CLASSIC 8

/* Identifier ranges: 11-bit base format and 29-bit extended format. */
#define GW_SFF_MASK 0x000007ffU
#define GW_EFF_MASK 0x1fffffffU

/*
 * Frame flags (struct gw_frame, flags). GW_F_BRS and GW_F_ESI are only
 * meaningful together with GW_F_FD; GW_F_RTR only without it, as CAN FD
 * has no remote frames.
 */
#define GW_F_EFF 0x01 /* 29-bit identifier */
#define GW_F_RTR 0x02 /* remote transmission request */
#define GW_F_FD	 0x04 /* CAN FD frame format */
#define GW_F_BRS 0x08 /* CAN FD bit rate switch */
#define GW_F_ESI 0x10 /* CAN FD error state indicator */
#define GW_F_ALL (GW_F_EFF | GW_F_RTR | GW_F_FD | GW_F_BRS | GW_F_ESI)

/*
 * The buses. GW_BUS_LOCAL is the feed to a local process on the same
 * machine (UDP to the loopback address); frames never come in on it.
 * The values index arrays of per-bus state, GW_BUS_N long.
 */
enum gw_bus { GW_BUS_CAN, GW_BUS_T1S, GW_BUS_LOCAL, GW_BUS_N };

struct gw_frame {
	uint32_t id;   /* 11 or 29 bits (GW_F_EFF), no flag bits */
	uint8_t len;   /* payload length in bytes, 0 to GW_MAX_DATA */
	uint8_t flags; /* GW_F_* */
	uint8_t data[GW_MAX_DATA];
};

#endif /* GW_FRAME_H */
