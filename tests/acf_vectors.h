/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Golden IEEE 1722 frames, shared by the codec tests (test_acf.c) and the
 * capture file writer (acf_pcap.c). V vectors are valid frames, B vectors
 * malformed ones; acf_vectors.c says what each holds.
 */

#ifndef ACF_VECTORS_H
#define ACF_VECTORS_H

#include <stddef.h>
#include <stdint.h>

enum t_vec_id {
	T_V1,
	T_V2,
	T_V3,
	T_V4,
	T_V5,
	T_V6,
	T_V7,
	T_V8,
	T_V9,
	T_V10,
	T_V11,
	T_V12,
	T_B1,
	T_B2,
	T_B3,
	T_B4,
	T_B5,
	T_B6,
	T_B7,
	T_B8,
	T_B9,
	T_B10,
	T_B11,
	T_B12,
	T_B13,
	T_B14,
	T_B15,
	T_VEC_N
};

struct t_vec {
	const char *name;
	const uint8_t *buf;
	size_t len;
};

extern const struct t_vec t_vecs[T_VEC_N];

#endif /* ACF_VECTORS_H */
