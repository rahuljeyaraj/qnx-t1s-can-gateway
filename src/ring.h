/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The frame ring: the last RING_FRAMES frames that the buses delivered,
 * each with a sequence number, for the app channel to hand to local
 * processes.
 *
 * Sequence numbers start at 1 and go up by one per frame; 0 never names
 * a frame, so a reader can use it for "none yet". The ring also keeps
 * the bus and identifier of the last RING_IDS frames, so that a reader
 * that fell behind can learn how many of the frames it wanted were
 * overwritten before it read them.
 *
 * The ring has no lock of its own; the caller serialises access.
 *
 * Portable C99: standard headers only.
 */

#ifndef RING_H
#define RING_H

#include <stdbool.h>
#include <stdint.h>

#include "gw_frame.h"

#define RING_FRAMES 64	 /* frames kept whole */
#define RING_IDS    1024 /* frames whose bus and identifier are kept */

struct ring_entry {
	uint32_t seq; /* 0 = never written */
	uint8_t bus;  /* enum gw_bus */
	struct gw_frame f;
};

struct ring_id {
	uint32_t seq;
	uint32_t id;
	uint8_t bus;
	uint8_t flags;
};

struct ring {
	uint32_t last; /* sequence number of the newest frame; 0 = none */
	struct ring_entry e[RING_FRAMES];
	struct ring_id ids[RING_IDS];
};

void ring_init(struct ring *r);
uint32_t ring_push(struct ring *r, enum gw_bus bus, const struct gw_frame *f);
const struct ring_entry *ring_get(const struct ring *r, uint32_t seq);
const struct ring_id *ring_get_id(const struct ring *r, uint32_t seq);
uint32_t ring_oldest(const struct ring *r);

#endif /* RING_H */
