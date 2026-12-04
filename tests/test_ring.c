/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the frame ring in ring.c: sequence numbers, which frames stay
 * whole, which keep only their identifier, and the wrap of the sequence
 * number.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "gw_frame.h"
#include "ring.h"
#include "t.h"

static struct ring r;

static struct gw_frame
frame(uint32_t id, uint8_t b0)
{
	struct gw_frame f;

	memset(&f, 0, sizeof(f));
	f.id = id;
	f.len = 1;
	f.data[0] = b0;
	return (f);
}

static void
test_empty(void)
{
	ring_init(&r);
	T_EQ_U32(r.last, 0);
	T_EQ_U32(ring_oldest(&r), 1);
	T_ASSERT(ring_get(&r, 0) == NULL);
	T_ASSERT(ring_get(&r, 1) == NULL);
	T_ASSERT(ring_get_id(&r, 1) == NULL);
}

static void
test_push_and_get(void)
{
	const struct ring_entry *e;
	struct gw_frame f;

	ring_init(&r);
	f = frame(0x330, 7);
	T_EQ_U32(ring_push(&r, GW_BUS_CAN, &f), 1);
	f = frame(0x130, 8);
	T_EQ_U32(ring_push(&r, GW_BUS_T1S, &f), 2);
	T_EQ_U32(r.last, 2);

	e = ring_get(&r, 1);
	if (T_ASSERT(e != NULL)) {
		T_EQ_U32(e->seq, 1);
		T_EQ_U32(e->bus, GW_BUS_CAN);
		T_EQ_U32(e->f.id, 0x330);
		T_EQ_U32(e->f.data[0], 7);
	}
	e = ring_get(&r, 2);
	if (T_ASSERT(e != NULL)) {
		T_EQ_U32(e->bus, GW_BUS_T1S);
		T_EQ_U32(e->f.id, 0x130);
	}
	T_ASSERT(ring_get(&r, 3) == NULL);
}

/* After RING_FRAMES more frames, a frame keeps only its identifier. */
static void
test_overwrite(void)
{
	const struct ring_id *id;
	struct gw_frame f;
	uint32_t i;

	ring_init(&r);
	for (i = 1; i <= RING_FRAMES + 10; i++) {
		f = frame(0x100 + i, (uint8_t)i);
		ring_push(&r, i % 2 == 0 ? GW_BUS_T1S : GW_BUS_CAN, &f);
	}
	T_EQ_U32(ring_oldest(&r), 11);
	T_ASSERT(ring_get(&r, 10) == NULL);
	T_ASSERT(ring_get(&r, 11) != NULL);
	T_ASSERT(ring_get(&r, RING_FRAMES + 10) != NULL);
	id = ring_get_id(&r, 10);
	if (T_ASSERT(id != NULL)) {
		T_EQ_U32(id->id, 0x10a);
		T_EQ_U32(id->bus, GW_BUS_T1S);
	}
}

/* After RING_IDS frames, nothing of a frame is kept. */
static void
test_ids_overwritten(void)
{
	struct gw_frame f;
	uint32_t i;

	ring_init(&r);
	f = frame(0x320, 0);
	for (i = 1; i <= RING_IDS + 1; i++)
		ring_push(&r, GW_BUS_CAN, &f);
	T_ASSERT(ring_get_id(&r, 1) == NULL);
	T_ASSERT(ring_get_id(&r, 2) != NULL);
}

/* Sequence numbers skip 0 when they wrap. */
static void
test_wrap(void)
{
	struct gw_frame f;

	ring_init(&r);
	r.last = UINT32_MAX - 1;
	f = frame(0x320, 0);
	T_EQ_U32(ring_push(&r, GW_BUS_CAN, &f), UINT32_MAX);
	T_EQ_U32(ring_push(&r, GW_BUS_CAN, &f), 1);
	T_ASSERT(ring_get(&r, UINT32_MAX) != NULL);
	T_ASSERT(ring_get(&r, 1) != NULL);
}

static const struct t_case cases[] = {
	T_CASE(test_empty),
	T_CASE(test_push_and_get),
	T_CASE(test_overwrite),
	T_CASE(test_ids_overwritten),
	T_CASE(test_wrap),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
