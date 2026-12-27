/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - FST4W: the (240,74) LDPC code and its CRC
 *
 *  A port of WSJT-X lib/fst4 (get_crc24.f90, encode240_74.f90,
 *  decode240_74.f90, fastosd240_74.f90; WSJT-X is Copyright (C) 2001-2024
 *  Joseph H Taylor, Jr, K1JT, and the WSJT Development Group, GPL-3.0).
 *  The algorithms and tables are theirs, unchanged; only the language
 *  differs. A FST4W message is 50 bits; a 24-bit CRC follows them, and
 *  the 74 bits are coded into 240.
 *
 *  Bits are one byte each, 0 or 1, in the order WSJT-X numbers them.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FST4W_LDPC_N 240
#define FST4W_LDPC_K 74
#define FST4W_MSG_BITS 50

/* The CRC-24 of bits[0..len-1] (get_crc24): over 50 message bits and 24
 * zeros it is the CRC to append; over all 74 bits it is 0 when they
 * check. */
uint32_t fst4w_crc24(const uint8_t *bits, int len);

/* 50 message bits -> the 74 with their CRC. */
void fst4w_add_crc(const uint8_t msg50[FST4W_MSG_BITS], uint8_t msg74[FST4W_LDPC_K]);

/* 74 bits -> the 240-bit codeword (encode240_74). */
void fst4w_encode(const uint8_t msg74[FST4W_LDPC_K], uint8_t cw[FST4W_LDPC_N]);

/*
 * Decode 240 log-likelihood ratios (positive: a 1) as decode240_74 with
 * no a-priori bits: belief propagation, then ordered-statistics decoding
 * of order `norder` with `keff` information bits, `maxosd` times.
 * Returns the hard errors against llr (>= 0) and fills msg74 and cw, or
 * -1 when no codeword with a good CRC was found.
 */
int fst4w_ldpc_decode(const float llr[FST4W_LDPC_N], int keff, int maxosd, int norder,
                      uint8_t msg74[FST4W_LDPC_K], uint8_t cw[FST4W_LDPC_N]);

#ifdef __cplusplus
}
#endif
