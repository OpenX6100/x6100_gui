/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Xiegu X6100 LVGL GUI
 *
 *  Copyright (c) 2024 Georgy Dyuldin aka R2RFE
 */

#include "worker.h"

#include "gfsk.h"
#include "ft2.h"
#include "msg_encode.h"
#include "call_table.h"
#include "contest_msg.h"

#include "lvgl/lvgl.h"
#include <ft8lib/constants.h>
#include <ft8lib/decode.h>
#include <ft8lib/encode.h>
#include <ft8lib/message.h>
#include <liquid/liquid.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <ctype.h>
#include <pthread.h>

#define MAX_CANDIDATES 200
#define MAX_DECODED_MESSAGES 50
#define LDPC_ITERATIONS 25
#define TIME_OSR 4               // Time oversampling rate (symbol subdivision)
#define FREQ_OSR 2               // Frequency oversampling rate (bin subdivision)
#define FTXLIB_MIN_SCORE_DEFAULT 10
#define FTXLIB_MIN_SCORE_PATH "/mnt/ft8lib_min_score.txt"
#define DECODE_BLOCK_STRIDE 2    // Try to decode each N block
#define EARLY_LDPC_ITERATIONS 25 // LDPC iterations on early decoding

static float complex *time_buf;
static float complex *freq_buf;
static fftplan        fft;
static windowf        frame_window;
static float         *rx_window = NULL;

static float symbol_period;
static int   block_size;
static int   subblock_size;
static int   nfft;

static uint8_t n_tones;  // Number of tones for generate message and check minimal length for rx
static uint8_t sync_num; // Length of sync

/* The signal report (snr_vs_background): the receive filter in bins */
static int snr_lo_bin, snr_hi_bin;
static void wf_power_init(void);

/* Decode score threshold (minimum candidate score). Initialised from
 * FTXLIB_MIN_SCORE_PATH on first ftx_worker_init() so a power user can
 * tweak sensitivity vs false-positive rate without a rebuild. The file is
 * (re)created with the default value when missing or unparsable. */
static int             ft8lib_min_score = FTXLIB_MIN_SCORE_DEFAULT;

static void ftx_min_score_write_default(void) {
    FILE *wf = fopen(FTXLIB_MIN_SCORE_PATH, "w");
    if (!wf) return;
    fprintf(wf, "%d\n", FTXLIB_MIN_SCORE_DEFAULT);
    fclose(wf);
}

static void ftx_min_score_load_or_create(void) {
    FILE *f = fopen(FTXLIB_MIN_SCORE_PATH, "r");
    if (!f) {
        if (errno == ENOENT) {
            ftx_min_score_write_default();
        }
        ft8lib_min_score = FTXLIB_MIN_SCORE_DEFAULT;
        return;
    }
    int val = FTXLIB_MIN_SCORE_DEFAULT;
    if (fscanf(f, "%d", &val) != 1)
        val = FTXLIB_MIN_SCORE_DEFAULT;
    fclose(f);
    ft8lib_min_score = val;
    if (val == FTXLIB_MIN_SCORE_DEFAULT)
        ftx_min_score_write_default();
}

static int             num_candidates;
static ftx_candidate_t candidate_list[MAX_CANDIDATES];
static ftx_message_t   decoded[MAX_DECODED_MESSAGES];
static ftx_message_t  *decoded_hashtable[MAX_DECODED_MESSAGES];
static ftx_waterfall_t wf;
static int             find_candidates_at;
static char            own_call[12]; /* kept in the hash table, see remember_own_call() */
/* The callsign table: both threads use it */
static pthread_mutex_t  hash_mux = PTHREAD_MUTEX_INITIALIZER;

static void decode_messages(const ftx_waterfall_t *wf, int *num_candidates, ftx_candidate_t *candidate_list,
                            ftx_message_t *decoded, ftx_message_t **decoded_hashtable, int ldpc_iterations,
                            decoded_msg_cb msg_cb, void *user_data);

static int get_message_snr(const ftx_waterfall_t *wf, const ftx_candidate_t *candidate, ftx_message_t *msg);

/*
 * A station answering a non-standard call (KF0QGT/6Y) sends it as a hash:
 * "<KF0QGT/6Y> W1ABC -05". It decodes only with that hash in the table,
 * and the table forgets a call after a few slots. Encoding "CQ <own call>"
 * puts it there; done every slot, so a call to us decodes even before our
 * first transmission and after a long pause.
 */
static void remember_own_call(void) {
    ftx_message_t msg;
    char          text[20];

    if (own_call[0] == '\0') {
        return;
    }
    snprintf(text, sizeof(text), "CQ %s", own_call);
    ftx_message_init(&msg);
    pthread_mutex_lock(&hash_mux);
    ftx_message_encode(&msg, &ftx_call_table_if, text);
    pthread_mutex_unlock(&hash_mux);
}

void ftx_worker_set_own_call(const char *call) {
    if (call == NULL || strlen(call) >= sizeof(own_call)) {
        own_call[0] = '\0';
        return;
    }
    strcpy(own_call, call);
}

/**
 * Init worker
 */
void ftx_worker_init(int sample_rate, ftx_protocol_t protocol) {
    ftx_min_score_load_or_create();
    wf_power_init();
    float slot_period;

    switch ((int)protocol) {
    case FTX_PROTOCOL_FT2:
        /* FT4 at twice the speed (ft2.h) */
        slot_period = FT2_SLOT_TIME;
        symbol_period = FT2_SYMBOL_PERIOD;
        n_tones = FT4_NN;
        sync_num = FT4_NUM_SYNC;
        break;
    case FTX_PROTOCOL_FT8:
        slot_period = FT8_SLOT_TIME;
        symbol_period = FT8_SYMBOL_PERIOD;
        n_tones = FT8_NN;
        sync_num = FT8_NUM_SYNC;
        break;
    case FTX_PROTOCOL_FT4:
        slot_period = FT4_SLOT_TIME;
        symbol_period = FT4_SYMBOL_PERIOD;
        n_tones = FT4_NN;
        sync_num = FT4_NUM_SYNC;
        break;
    default:
        LV_LOG_ERROR("Unsupported protocol: %lu", protocol);
        return;
    }
    int num_samples = slot_period * sample_rate;

    ftx_call_table_reset();
    remember_own_call();

    /* FT8 decoder */

    block_size = (int)(sample_rate * symbol_period); // samples corresponding to one FSK symbol
    subblock_size = block_size / TIME_OSR;

    const int max_blocks = (int)(slot_period / symbol_period);
    // TODO: skip bins outside filter
    const int num_bins = sample_rate * symbol_period / 2;

    const size_t mag_stride = (size_t)TIME_OSR * (size_t)FREQ_OSR * (size_t)num_bins * sizeof(WF_ELEM_T);
    if (mag_stride == 0 || (size_t)max_blocks > SIZE_MAX / mag_stride) {
        LV_LOG_ERROR("FT8 worker: mag_size calculation overflow");
        goto error_cleanup;
    }

    size_t mag_size = (size_t)max_blocks * mag_stride;

    wf.max_blocks = max_blocks;
    wf.num_bins = num_bins;
    wf.time_osr = TIME_OSR;
    wf.freq_osr = FREQ_OSR;
    wf.block_stride = TIME_OSR * FREQ_OSR * num_bins;
    wf.mag = (uint8_t *)malloc(mag_size);
    if (!wf.mag) {
        LV_LOG_ERROR("FT8 worker: wf.mag malloc failed");
        goto error_cleanup;
    }
    wf.protocol = ftx_lib_protocol(protocol);   /* FT2 decodes as FT4 */
    snr_lo_bin = 0;                                /* the whole band until ftx_worker_set_filter() */
    snr_hi_bin = num_bins;

    find_candidates_at = n_tones - sync_num;

    /* FT8 DSP */
    nfft = block_size * FREQ_OSR;
    float fft_norm = 2.0f / nfft;
    time_buf = (float complex *)malloc(nfft * sizeof(float complex));
    freq_buf = (float complex *)malloc(nfft * sizeof(float complex));
    if (!time_buf || !freq_buf) {
        LV_LOG_ERROR("FT8 worker: time_buf/freq_buf malloc failed");
        goto error_cleanup;
    }
    fft = fft_create_plan(nfft, time_buf, freq_buf, LIQUID_FFT_FORWARD, 0);
    frame_window = windowf_create(nfft);

    rx_window = malloc(nfft * sizeof(float));
    if (!rx_window) {
        LV_LOG_ERROR("FT8 worker: rx_window malloc failed");
        goto error_cleanup;
    }
    float window_norm = 2.0f / nfft;

    for (uint16_t i = 0; i < nfft; i++) {
        rx_window[i] = liquid_hann(i, nfft) * window_norm;
    }

    ftx_worker_reset();
    return;

error_cleanup:
    ftx_worker_free();
}

/**
 * Cleanup worker. Safe to call multiple times or on a half-initialised
 * worker (partial allocations are skipped via NULL checks).
 */
void ftx_worker_free() {
    if (wf.mag) {
        free(wf.mag);
        wf.mag = NULL;
    }
    if (frame_window) {
        windowf_destroy(frame_window);
        frame_window = NULL;
    }
    if (fft) {
        fft_destroy_plan(fft);
        fft = NULL;
    }
    if (time_buf) {
        free(time_buf);
        time_buf = NULL;
    }
    if (freq_buf) {
        free(freq_buf);
        freq_buf = NULL;
    }
    if (rx_window) {
        free(rx_window);
        rx_window = NULL;
    }
}

/**
 * Reset worker
 */
void ftx_worker_reset() {
    /* Once a slot: a reset follows the one at a full waterfall at the boundary */
    if (wf.num_blocks > 0) {
        pthread_mutex_lock(&hash_mux);
        ftx_call_table_age(10);
        pthread_mutex_unlock(&hash_mux);
    }
    remember_own_call();
    wf.num_blocks = 0;
    num_candidates = 0;
    // Initialize hash table pointers
    for (int i = 0; i < MAX_DECODED_MESSAGES; ++i) {
        decoded_hashtable[i] = NULL;
    }
}

bool ftx_worker_generate_tx_samples(const char *text, const uint16_t signal_freq, const uint32_t sample_rate,
                                    int16_t **samples, uint32_t *n_samples) {
    ftx_message_t msg;
    ftx_message_init(&msg);
    pthread_mutex_lock(&hash_mux);
    ftx_message_rc_t rc = ftx_encode_text(&msg, &ftx_call_table_if, text);
    pthread_mutex_unlock(&hash_mux);

    if (rc != FTX_MESSAGE_RC_OK) {
        LV_LOG_ERROR("Cannot parse message %i", rc);
        return false;
    }

    uint8_t tones[n_tones];
    float   symbol_bt;

    switch (wf.protocol) {
    case FTX_PROTOCOL_FT8:
        ft8_encode(msg.payload, tones);
        symbol_bt = FT8_SYMBOL_BT;
        break;
    case FTX_PROTOCOL_FT4:
        ft4_encode(msg.payload, tones);
        symbol_bt = FT4_SYMBOL_BT;
        break;
    }

    int16_t *out = gfsk_synth(tones, n_tones, signal_freq, symbol_bt, symbol_period, sample_rate, n_samples);
    if (!out) {
        LV_LOG_ERROR("gfsk_synth allocation failed");
        return false;
    }
    *samples = out;
    return true;
}

void ftx_worker_put_rx_samples(float *samples, uint32_t n_samples) {
    if (wf.num_blocks >= wf.max_blocks) {
        LV_LOG_ERROR("FT8 wf is full");
        return;
    }

    if (n_samples != block_size) {
        LV_LOG_ERROR("n_samples(%llu) is not equal expected block size(%llu)", n_samples, block_size);
        return;
    }

    float *frame_ptr;
    int    offset    = wf.num_blocks * wf.block_stride;
    int    frame_pos = 0;

    for (int time_sub = 0; time_sub < wf.time_osr; time_sub++) {
        windowf_write(frame_window, &samples[frame_pos], subblock_size);
        frame_pos += subblock_size;

        windowf_read(frame_window, &frame_ptr);

        for (size_t i = 0; i < nfft; i++) {
            time_buf[i] = rx_window[i] * frame_ptr[i];
        }

        fft_execute(fft);

        for (int freq_sub = 0; freq_sub < wf.freq_osr; freq_sub++)
            for (int bin = 0; bin < wf.num_bins; bin++) {
                int           src_bin = (bin * wf.freq_osr) + freq_sub;
                complex float freq = freq_buf[src_bin];
                float         mag2 = crealf(freq * conjf(freq));
                float         db = 10.0f * log10f(mag2);
                int           scaled = (int16_t)(db * 2.0f + 240.0f);

                if (scaled < 0) {
                    scaled = 0;
                } else if (scaled > 255) {
                    scaled = 255;
                }

                wf.mag[offset] = scaled;
                offset++;
            }
    }
    wf.num_blocks++;
}

void ftx_worker_decode(decoded_msg_cb msg_cb, bool last, void *user_data) {
    if (wf.num_blocks >= find_candidates_at) {
        if (num_candidates == 0) {
            num_candidates = ftx_find_candidates(&wf, MAX_CANDIDATES, candidate_list, ft8lib_min_score);
        } else if (last) {
            // Last decoding
            decode_messages(&wf, &num_candidates, candidate_list, decoded, decoded_hashtable, LDPC_ITERATIONS, msg_cb,
                            user_data);
        } else if (wf.num_blocks % DECODE_BLOCK_STRIDE == 0) {
            // incremental decoding
            decode_messages(&wf, &num_candidates, candidate_list, decoded, decoded_hashtable, EARLY_LDPC_ITERATIONS,
                            msg_cb, user_data);
        }
    }
}

int ftx_worker_get_block_size() {
    return block_size;
}

bool ftx_worker_is_full() {
    return wf.max_blocks <= wf.num_blocks;
}

static void decode_messages(const ftx_waterfall_t *wf, int *num_candidates, ftx_candidate_t *candidate_list,
                            ftx_message_t *decoded, ftx_message_t **decoded_hashtable, int ldpc_iterations,
                            decoded_msg_cb msg_cb, void *user_data) {
    // Go over candidates and attempt to decode messages

    if (!num_candidates || *num_candidates <= 0) return;

    /* Use fixed-size array sized to MAX_CANDIDATES instead of a VLA based
     * on *num_candidates so a zero value cannot create a zero-length VLA
     * (undefined behaviour). The early-return guard above makes this safe. */
    int to_delete_idx[MAX_CANDIDATES];
    int to_delete_size = 0;

    for (int idx = 0; idx < *num_candidates; ++idx) {
        const ftx_candidate_t *cand = &candidate_list[idx];

        // Skip candidates, that are not fully received
        if ((cand->time_offset + n_tones - sync_num) >= wf->num_blocks) {
            continue;
        }

        to_delete_idx[to_delete_size++] = idx;

        ftx_message_t       message;
        ftx_decode_status_t status;
        if (!ftx_decode_candidate(wf, cand, ldpc_iterations, &message, &status)) {
            if (status.ldpc_errors > 0) {
                LV_LOG_INFO("LDPC decode: %d errors", status.ldpc_errors);
            } else if (status.crc_calculated != status.crc_extracted) {
                LV_LOG_INFO("CRC mismatch!");
            }
            continue;
        }

        float freq_hz = (cand->freq_offset + (float)cand->freq_sub / FREQ_OSR) / symbol_period;
        float time_sec = (cand->time_offset + (float)cand->time_sub / TIME_OSR) * symbol_period;

        LV_LOG_INFO("Checking hash table for %4.1fs / %4.1fHz [%d]...", time_sec, freq_hz, cand->score);
        int  idx_hash = message.hash % MAX_DECODED_MESSAGES;
        bool found_empty_slot = false;
        bool found_duplicate = false;
        int  probes = 0;
        do {
            if (decoded_hashtable[idx_hash] == NULL) {
                LV_LOG_INFO("Found an empty slot");
                found_empty_slot = true;
            } else if ((decoded_hashtable[idx_hash]->hash == message.hash) &&
                       (0 == memcmp(decoded_hashtable[idx_hash]->payload, message.payload, sizeof(message.payload)))) {
                LV_LOG_INFO("Found a duplicate!");
                found_duplicate = true;
            } else {
                LV_LOG_INFO("Hash table clash!");
                idx_hash = (idx_hash + 1) % MAX_DECODED_MESSAGES;
                probes++;
            }
        } while (!found_empty_slot && !found_duplicate && probes < MAX_DECODED_MESSAGES);

        if (found_empty_slot) {
            // Fill the empty hashtable slot
            memcpy(&decoded[idx_hash], &message, sizeof(message));
            decoded_hashtable[idx_hash] = &decoded[idx_hash];

            char             text[FTX_CONTEST_TEXT_LEN];
            pthread_mutex_lock(&hash_mux);
            ftx_message_rc_t unpack_status = ftx_message_decode(&message, &ftx_call_table_if, text);
            /* Contest and DXpedition messages ft8_lib can't unpack */
            if (unpack_status != FTX_MESSAGE_RC_OK && ftx_contest_decode(&message, &ftx_call_table_if, text, sizeof(text)))
                unpack_status = FTX_MESSAGE_RC_OK;
            pthread_mutex_unlock(&hash_mux);
            if (unpack_status != FTX_MESSAGE_RC_OK) {
                LV_LOG_INFO("Error [%d] while unpacking!", (int)unpack_status);
            } else {
                int snr = get_message_snr(wf, cand, &message);
                msg_cb(text, snr, freq_hz, time_sec, user_data);
            }
        }
    }
    // Remove decoded candidate;
    ftx_delete_candidates(to_delete_idx, to_delete_size, candidate_list, num_candidates);
}

/*
 * The signal report, as WSJT-X makes it: the power of the decoded tones
 * against the band's background at that frequency, scaled to 2500 Hz.
 * ft8_lib's ftx_get_snr() measures against the weakest of the station's
 * other tones instead, which stops falling with the signal: in FT8 every
 * station below about -8 dB read -8 or so (-18 read -8), and FT4/FT2 were
 * off too. Checked on a PC against WSJT-X's jt9 with ft8sim/ft4sim signals
 * of known SNR (FT2: the FT4 ones played twice as fast).
 *
 * Result (PC, 3 files a level): FT8 equal to jt9 from -18 to 0 dB, FT4 and
 * FT2 within 1 dB. Reports are kept to WSJT-X's range: FT8 -24, FT4/FT2
 * -21, at most +49 (the most the message format carries).
 *
 * The background: the bins within SNR_NOISE_HZ either side of the signal
 * (its own tones left out), over every symbol of the message. Its lower
 * quartile, divided by ln(4/3), is the mean noise per bin for noise alone
 * (power in a bin is exponentially distributed), and other stations
 * nearby barely move a quartile.
 */
#define SNR_NOISE_HZ   300.0f
#define SNR_NOISE_MAX  8192
#define SNR_MAX_DB     49        /* the highest report the message format carries */

static __thread float snr_noise[SNR_NOISE_MAX];
static float wf_power_lut[256];         /* waterfall value (dB * 2 + 240) to power */

static void wf_power_init(void) {
    for (int i = 0; i < 256; i++) {
        wf_power_lut[i] = powf(10.0f, ((float)i - 240.0f) / 20.0f);
    }
}

/* The k-th smallest of v[0..n-1], reordering v (quickselect). */
static float kth_smallest(float *v, int n, int k) {
    int lo = 0, hi = n - 1;
    while (lo < hi) {
        float pivot = v[(lo + hi) / 2];
        int   i = lo, j = hi;
        while (i <= j) {
            while (v[i] < pivot) i++;
            while (v[j] > pivot) j--;
            if (i <= j) {
                float t = v[i];
                v[i++] = v[j];
                v[j--] = t;
            }
        }
        if (k <= j) {
            hi = j;
        } else if (k >= i) {
            lo = i;
        } else {
            break;
        }
    }
    return v[k];
}

/* The decoded tones' mean power at one time and frequency step (symbol
 * `to` sub-step `ts`, bin `fo` sub-step `fs`); 0 when out of range. */
static double tone_power(const ftx_waterfall_t *wf, int to, int ts, int fo, int fs, const uint8_t *tones,
                         int n_tones, int n_items) {
    double sig = 0.0;
    int    ns = 0;

    if (fo < 0 || fo + n_items > wf->num_bins) {
        return 0.0;
    }
    for (int i = 0; i < n_tones; i++) {
        int block = to + i;
        if (block < 0) {
            continue;
        }
        if (block >= wf->num_blocks) {
            break;
        }
        const uint8_t *row = wf->mag + (((size_t)block * wf->time_osr + ts) * wf->freq_osr + fs) * wf->num_bins;
        sig += wf_power_lut[row[fo + tones[i]]];
        ns++;
    }
    return ns ? sig / ns : 0.0;
}

static int snr_vs_background(const ftx_waterfall_t *wf, const ftx_candidate_t *c, const uint8_t *tones, int n_tones) {
    const int n_items = (wf->protocol == FTX_PROTOCOL_FT8) ? 8 : 4;
    /* WSJT-X's lowest reports: FT8 -24, FT4 -21 (FT2 decodes as FT4) */
    const int floor_db = (wf->protocol == FTX_PROTOCOL_FT8) ? -24 : -21;
    int       w = (int)(SNR_NOISE_HZ * symbol_period + 0.5f);   /* bins are one tone spacing wide */
    int       lo, hi, nn = 0;

    if (w < 8) {
        w = 8;
    }
    /* The background inside the receive filter only: past its edges the
     * bins are quieter than the band, which would read stations near an
     * edge far too strong. */
    lo = LV_MAX(c->freq_offset - w, snr_lo_bin);
    hi = LV_MIN(c->freq_offset + n_items + w, snr_hi_bin);
    for (int i = 0; i < n_tones; i++) {
        int block = c->time_offset + i;
        if (block < 0) {
            continue;
        }
        if (block >= wf->num_blocks) {
            break;
        }
        const uint8_t *row = wf->mag + (((size_t)block * wf->time_osr + c->time_sub) * wf->freq_osr + c->freq_sub) *
                                           wf->num_bins;
        for (int b = lo; b < hi && nn < SNR_NOISE_MAX; b++) {
            if (b >= c->freq_offset && b < c->freq_offset + n_items) {
                continue;
            }
            snr_noise[nn++] = wf_power_lut[row[b]];
        }
    }
    if (nn < 16) {
        return floor_db;
    }
    float noise = kth_smallest(snr_noise, nn, nn / 4) / logf(4.0f / 3.0f);

    /* A station may be decoded at a step half a bin or a time sub-step off
     * its tones, which then fall between two bins or straddle two symbols
     * and read low (FT8 at 0 dB read -4). Its power is taken at the
     * decode's step and one step either side in frequency and in time, the
     * strongest. (Floor division: a station that started early has a
     * negative time offset.) */
    double s_best = 0.0;
    for (int dt = -1; dt <= 1; dt++) {
        int tq = c->time_offset * wf->time_osr + c->time_sub + dt;
        int to = (tq >= 0) ? tq / wf->time_osr : -((-tq + wf->time_osr - 1) / wf->time_osr);
        int ts = tq - to * wf->time_osr;
        for (int df = -1; df <= 1; df++) {
            int fq = c->freq_offset * wf->freq_osr + c->freq_sub + df;
            if (fq < 0) {
                continue;
            }
            double sp = tone_power(wf, to, ts, fq / wf->freq_osr, fq % wf->freq_osr, tones, n_tones, n_items);
            if (sp > s_best) {
                s_best = sp;
            }
        }
    }
    float ratio = (float)s_best / noise - 1.0f;
    if (ratio <= 0.0f) {
        return floor_db;
    }
    /* per bin (one tone spacing) to 2500 Hz */
    int snr = (int)lroundf(10.0f * log10f(ratio * (1.0f / symbol_period) / 2500.0f));
    return snr < floor_db ? floor_db : snr > SNR_MAX_DB ? SNR_MAX_DB : snr;
}

void ftx_worker_set_filter(int low_hz, int high_hz) {
    int nb = wf.num_bins;
    snr_lo_bin = LV_MAX(0, (int)(low_hz * symbol_period));
    snr_hi_bin = LV_MIN(nb, (int)(high_hz * symbol_period + 0.999f));
    if (snr_hi_bin <= snr_lo_bin) {
        snr_lo_bin = 0;
        snr_hi_bin = nb;
    }
}

static int get_message_snr(const ftx_waterfall_t *wf, const ftx_candidate_t *candidate, ftx_message_t *msg) {
    uint8_t n_tones = (wf->protocol == FTX_PROTOCOL_FT4) ? FT4_NN : FT8_NN;
    uint8_t tones[n_tones];

    if (wf->protocol == FTX_PROTOCOL_FT4) {
        ft4_encode(msg->payload, tones);
    } else {
        ft8_encode(msg->payload, tones);
    }
    return snr_vs_background(wf, candidate, tones, n_tones);
}
