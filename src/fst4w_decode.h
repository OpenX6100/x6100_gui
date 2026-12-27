/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - FST4W-120 receiver
 *
 *  FST4W is WSJT-X's successor to WSPR for weak-signal beacons, and most
 *  of what is heard on 630 m and 2200 m: 4-GFSK, 160 symbols of
 *  0.683 s (8200 samples at 12 kHz) in the same 2-minute slot as WSPR,
 *  1.46 Hz tone spacing, 50-bit messages with a CRC-24 in a (240,74)
 *  LDPC code, about 1.4 dB more sensitive than WSPR.
 *
 *  A port of the FST4W part of WSJT-X lib/fst4_decode.f90 and
 *  lib/fst4/get_fst4_bitmetrics.f90, fst4_baseline.f90, genfst4.f90 and
 *  of the WSPR-type (0.6) messages of lib/77bit/packjt77.f90 (WSJT-X is
 *  Copyright (C) 2001-2024 Joseph H Taylor, Jr, K1JT, and the WSJT
 *  Development Group, GPL-3.0). What differs is where the samples come
 *  from: WSJT-X takes 12 kHz audio; this takes the 375 Hz complex
 *  baseband the WSPR worker already keeps (wspr_demod.h), centred on
 *  1500 Hz, so no second copy of the audio is needed. At 60 Hz a symbol
 *  is exactly 41 samples (WSJT-X: 40 at 58.5 Hz); 113.3 s of baseband
 *  (42500 samples) hold the whole transmission with the time search.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FST4W_SYMBOLS 160

/* The baseband the decoder takes: 375 Hz complex, at least this many
 * samples, the first one at the start of the 2-minute slot. */
#define FST4W_BB_RATE    375
#define FST4W_BB_SAMPLES 42500

typedef struct {
    char  call[16];   /* "K1ABC", "PJ4/K1ABC" (type 2), "<K1ABC>" or "<...>" (type 3) */
    char  grid[8];    /* 4 characters, 6 for type 3, "" for type 2 */
    int   dbm;        /* -1 for type 3, which carries no power */
    float snr_db;     /* in 2500 Hz */
    float freq_hz;    /* audio frequency of the lowest tone, as WSJT-X reports */
    float dt_s;       /* start relative to 1 s into the slot */
    int   errors;     /* hard errors corrected */
} fst4w_spot_t;

typedef void (*fst4w_spot_fn)(const fst4w_spot_t *spot, void *ctx);
typedef bool (*fst4w_stop_fn)(void *ctx);

/*
 * Decode every FST4W-120 signal in 1400-1600 Hz of a slot's baseband
 * (re/im, n >= FST4W_BB_SAMPLES samples at FST4W_BB_RATE around
 * center_hz). Calls spot for each, polls stop between candidates.
 * Returns the number decoded, or -1 when there is not enough baseband
 * or no memory.
 */
int fst4w_decode(const float *re, const float *im, long n, double center_hz,
                 fst4w_spot_fn spot, fst4w_stop_fn stop, void *ctx);

/* A type 1 message ("K1ABC FN42 37") as its 50 bits; false if it isn't
 * one. For tests and for a transmitter. */
bool fst4w_pack_type1(const char *call, const char *grid4, int dbm, uint8_t msg50[50]);

/* The 160 channel tones (0..3) of 50 message bits (genfst4). */
void fst4w_tones(const uint8_t msg50[50], uint8_t tones[FST4W_SYMBOLS]);

#ifdef __cplusplus
}
#endif
