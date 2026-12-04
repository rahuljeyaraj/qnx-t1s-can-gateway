/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The frame ring. See ring.h.
 *
 * Portable C99: standard headers only.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "gw_frame.h"
#include "ring.h"

/* Empties the ring; the next frame gets sequence number 1. */
void
ring_init(struct ring *r)
{
	memset(r, 0, sizeof(*r));
}

/*
 * Adds a frame that bus delivered and returns its sequence number. After
 * UINT32_MAX the numbers start again at 1, which readers see as a number
 * older than the one they hold.
 */
uint32_t
ring_push(struct ring *r, enum gw_bus bus, const struct gw_frame *f)
{
	struct ring_entry *e;
	struct ring_id *id;
	uint32_t seq;

	seq = r->last + 1;
	if (seq == 0)
		seq = 1;
	e = &r->e[seq % RING_FRAMES];
	e->seq = seq;
	e->bus = (uint8_t)bus;
	e->f = *f;
	id = &r->ids[seq % RING_IDS];
	id->seq = seq;
	id->id = f->id;
	id->bus = (uint8_t)bus;
	id->flags = f->flags;
	r->last = seq;
	return (seq);
}

/* Returns the frame with sequence number seq, or NULL if it is not kept. */
const struct ring_entry *
ring_get(const struct ring *r, uint32_t seq)
{
	const struct ring_entry *e;

	if (seq == 0)
		return (NULL);
	e = &r->e[seq % RING_FRAMES];
	return (e->seq == seq ? e : NULL);
}

/*
 * Returns the bus and identifier of the frame with sequence number seq,
 * or NULL if they are no longer kept.
 */
const struct ring_id *
ring_get_id(const struct ring *r, uint32_t seq)
{
	const struct ring_id *id;

	if (seq == 0)
		return (NULL);
	id = &r->ids[seq % RING_IDS];
	return (id->seq == seq ? id : NULL);
}

/*
 * Returns the sequence number of the oldest frame kept whole, or 1 if the
 * ring holds no frame yet.
 */
uint32_t
ring_oldest(const struct ring *r)
{
	return (r->last > RING_FRAMES ? r->last - RING_FRAMES + 1 : 1);
}
