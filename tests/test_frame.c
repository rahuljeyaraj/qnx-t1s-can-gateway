/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the frame type in gw_frame.h: the payload fits every CAN FD
 * length, the flags are separate bits that fit their field, and the bus
 * values index a GW_BUS_N array.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gw_frame.h"
#include "t.h"

static void
test_payload_size(void)
{
	struct gw_frame f;

	T_EQ_U32(GW_MAX_DATA, 64);
	T_EQ_U32(GW_MAX_DATA_CLASSIC, 8);
	T_EQ_U32(sizeof(f.data), GW_MAX_DATA);
	/* len holds every payload length up to the largest. */
	f.len = GW_MAX_DATA;
	T_EQ_U32(f.len, GW_MAX_DATA);
}

static void
test_id_masks(void)
{
	struct gw_frame f;

	T_EQ_U32(GW_SFF_MASK, (1U << 11) - 1);
	T_EQ_U32(GW_EFF_MASK, (1U << 29) - 1);
	/* id holds the largest extended identifier. */
	f.id = GW_EFF_MASK;
	T_EQ_U32(f.id, GW_EFF_MASK);
}

static void
test_flags(void)
{
	static const uint32_t flags[] = { GW_F_EFF, GW_F_RTR, GW_F_FD, GW_F_BRS,
		GW_F_ESI };
	uint32_t seen = 0;
	bool one_bit;
	size_t i;

	for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
		/* One bit each, and no two the same. */
		one_bit = flags[i] != 0 && (flags[i] & (flags[i] - 1)) == 0;
		if (!T_ASSERT(one_bit))
			t_diag("flag %zu is 0x%x", i, (unsigned)flags[i]);
		T_EQ_U32(seen & flags[i], 0);
		seen |= flags[i];
	}
	T_EQ_U32(GW_F_ALL, seen);
	/* Every flag fits the flags field. */
	T_EQ_U32((uint8_t)GW_F_ALL, GW_F_ALL);
}

static void
test_bus_values(void)
{
	T_EQ_U32(GW_BUS_CAN, 0);
	T_EQ_U32(GW_BUS_T1S, 1);
	T_EQ_U32(GW_BUS_LOCAL, 2);
	T_EQ_U32(GW_BUS_N, 3);
}

static const struct t_case cases[] = {
	T_CASE(test_payload_size),
	T_CASE(test_id_masks),
	T_CASE(test_flags),
	T_CASE(test_bus_values),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
