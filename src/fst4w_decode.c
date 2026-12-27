/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - FST4W-120 receiver
 *
 *  Ported from WSJT-X (lib/fst4_decode.f90 with iwspr=1, ntrperiod=120,
 *  hmod=1, ndepth=2; lib/fst4/get_fst4_bitmetrics.f90, fst4_baseline.f90,
 *  genfst4.f90; lib/77bit/packjt77.f90 for the 0.6 messages; Copyright
 *  (C) 2001-2024 Joseph H Taylor, Jr, K1JT, and the WSJT Development
 *  Group, GPL-3.0). The steps and constants are theirs; see the header
 *  for what differs and why. Comments name the WSJT-X routine each part
 *  comes from.
 */

#include "fst4w_decode.h"
#include "fst4w_ldpc.h"

#include <complex.h>
#include <liquid/liquid.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NN      FST4W_SYMBOLS
#define NSS     41                          /* samples a symbol at FS2 */
#define FS2     60.0                        /* Hz */
#define N1      FST4W_BB_SAMPLES            /* the big FFT, 113.3 s */
#define NFFT2   6800                        /* N1 * FS2 / 375 */
#define DF1     ((double)FST4W_BB_RATE / N1)
#define BAUD    (FS2 / NSS)                 /* 1.4634 Hz = 12000 / 8200 */
#define NSPSEC  60                          /* samples a second at FS2 */

#define NFQSO   1500.0                      /* the window's middle and */
#define NTOL    100.0                       /* half width, as WSJT-X's FST4W */
/* The noise baseline is fitted over the baseband's flat passband (the
 * worker's filter is flat to +-140 Hz), not WSJT-X's 1300-1700 Hz. */
#define NFA     1365.0
#define NFB     1635.0
#define MINSYNC 1.20f
#define MAXCAND 200                         /* as WSJT-X: a strong WSPR signal
                                             * takes several, and with 60 a
                                             * few of them hid a weak FST4W */

/* SNR: WSJT-X scales xsig/base by 390 for FST4W-120. Its spectrum and
 * symbol sums are on another scale than this baseband's, so this factor
 * was found by decoding fst4sim files of known SNR (-20 .. -30 dB). */
#ifndef FST4W_SNR_CALFAC
#define FST4W_SNR_CALFAC 390.0f
#endif

static const int isync1[8]  = {0, 1, 3, 2, 1, 0, 2, 3};
static const int isync2[8]  = {2, 3, 1, 0, 3, 2, 0, 1};
static const int graymap[4] = {0, 1, 3, 2};

/* ---- tones (genfst4) ------------------------------------------------------- */

static void tones_from_msg74(const uint8_t msg74[FST4W_LDPC_K], uint8_t tones[NN])
{
    uint8_t cw[FST4W_LDPC_N], itmp[120];

    fst4w_encode(msg74, cw);
    for (int i = 0; i < 120; i++) {
        int is = cw[2 * i + 1] + 2 * cw[2 * i];

        itmp[i] = is <= 1 ? is : (is == 2 ? 3 : 2);
    }
    for (int i = 0; i < 8; i++) {
        tones[i]       = isync1[i];
        tones[38 + i]  = isync2[i];
        tones[76 + i]  = isync1[i];
        tones[114 + i] = isync2[i];
        tones[152 + i] = isync1[i];
    }
    memcpy(tones + 8, itmp, 30);
    memcpy(tones + 46, itmp + 30, 30);
    memcpy(tones + 84, itmp + 60, 30);
    memcpy(tones + 122, itmp + 90, 30);
}

void fst4w_tones(const uint8_t msg50[50], uint8_t tones[NN])
{
    uint8_t m74[FST4W_LDPC_K];

    fst4w_add_crc(msg50, m74);
    tones_from_msg74(m74, tones);
}

/* ---- WSPR-type (0.6) messages (packjt77) ----------------------------------- */

#define NTOKENS 2063592
#define MAX22   4194304
#define NZZZ    46656

static const char A1[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char A2[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char A4[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ";

static uint32_t bits_get(const uint8_t *b, int from, int n)
{
    uint32_t v = 0;

    for (int i = 0; i < n; i++) v = (v << 1) | b[from + i];
    return v;
}

static void bits_put(uint8_t *b, int from, int n, uint32_t v)
{
    for (int i = 0; i < n; i++) b[from + i] = (v >> (n - 1 - i)) & 1;
}

/* ihashcall(c, m) */
static uint32_t hash_call(const char *call, int m)
{
    static const char C[] = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ/";
    uint64_t          n8  = 0;
    size_t            len = strlen(call);

    for (size_t i = 0; i < 11; i++) {
        const char *p = i < len ? strchr(C, call[i]) : NULL;
        int         j = p && *p ? (int)(p - C) : 0;

        n8 = 38 * n8 + (uint64_t)j;
    }
    return (uint32_t)((47055833459ULL * n8) >> (64 - m));
}

/* Calls heard here in type 1 and 2 messages, for the 22-bit hashes of
 * type 3 (save_hash_call). Most recent first. */
#define HASHES 64
static struct {
    uint32_t h;
    char     call[16];
} heard[HASHES];
static int n_heard;

static void hash_save(const char *call)
{
    uint32_t h = hash_call(call, 22);
    int      i;

    for (i = 0; i < n_heard; i++) {
        if (heard[i].h == h) break;
    }
    if (i == n_heard && n_heard < HASHES) n_heard++;
    if (i == HASHES) i = HASHES - 1;
    memmove(&heard[1], &heard[0], sizeof(heard[0]) * (size_t)i);
    heard[0].h = h;
    snprintf(heard[0].call, sizeof(heard[0].call), "%s", call);
}

static const char *hash_find(uint32_t h)
{
    for (int i = 0; i < n_heard; i++) {
        if (heard[i].h == h) return heard[i].call;
    }
    return NULL;
}

/* unpack28 for a standard call; false for anything else. */
static bool unpack28(uint32_t n28, char out[16])
{
    char c[7];
    int  i1, i2, i3, i4, i5, i6, k = 0;

    if (n28 < NTOKENS + MAX22) return false;
    n28 -= NTOKENS + MAX22;
    i1 = n28 / (36 * 10 * 27 * 27 * 27);
    n28 -= 36 * 10 * 27 * 27 * 27 * i1;
    i2 = n28 / (10 * 27 * 27 * 27);
    n28 -= 10 * 27 * 27 * 27 * i2;
    i3 = n28 / (27 * 27 * 27);
    n28 -= 27 * 27 * 27 * i3;
    i4 = n28 / (27 * 27);
    n28 -= 27 * 27 * i4;
    i5 = n28 / 27;
    i6 = n28 - 27 * i5;
    if (i1 > 36 || i2 > 35 || i3 > 9) return false;
    c[0] = A1[i1];
    c[1] = A2[i2];
    c[2] = (char)('0' + i3);
    c[3] = A4[i4];
    c[4] = A4[i5];
    c[5] = A4[i6];
    c[6] = '\0';
    /* adjustl, and no blank inside (the "QU1RK" test) */
    while (c[k] == ' ') k++;
    snprintf(out, 16, "%s", c + k);
    for (char *e = out + strlen(out); e > out && e[-1] == ' ';) *--e = '\0';
    if (strchr(out, ' ') || strlen(out) < 3) return false;
    return true;
}

static bool pack28(const char *call, uint32_t *n28)
{
    char cs[7];
    int  n = (int)strlen(call), iarea = -1, npdig = 0, nplet = 0, nslet = 0;

    for (int i = n - 1; i >= 1; i--) {
        if (call[i] >= '0' && call[i] <= '9') {
            iarea = i + 1;
            break;
        }
    }
    if (iarea < 0) return false;
    for (int i = 0; i < iarea - 1; i++) {
        if (call[i] >= '0' && call[i] <= '9') npdig++;
        if (call[i] >= 'A' && call[i] <= 'Z') nplet++;
    }
    for (int i = iarea; i < n; i++) {
        if (call[i] >= 'A' && call[i] <= 'Z') nslet++;
    }
    if (iarea < 2 || iarea > 3 || nplet == 0 || npdig >= iarea - 1 || nslet > 3 || n > 6)
        return false;
    snprintf(cs, sizeof(cs), "%s%-*s", iarea == 2 ? " " : "", iarea == 2 ? 5 : 6, call);
    const char *p1 = strchr(A1, cs[0]), *p2 = strchr(A2, cs[1]);
    const char *p4 = strchr(A4, cs[3]), *p5 = strchr(A4, cs[4]), *p6 = strchr(A4, cs[5]);

    if (!p1 || !p2 || !p4 || !p5 || !p6 || cs[2] < '0' || cs[2] > '9') return false;
    *n28 = (uint32_t)(36 * 10 * 27 * 27 * 27 * (p1 - A1) + 10 * 27 * 27 * 27 * (p2 - A2) +
                      27 * 27 * 27 * (cs[2] - '0') + 27 * 27 * (p4 - A4) + 27 * (p5 - A4) +
                      (p6 - A4)) +
           NTOKENS + MAX22;
    return true;
}

bool fst4w_pack_type1(const char *call, const char *g, int dbm, uint8_t msg50[50])
{
    uint32_t n28;

    if (!pack28(call, &n28) || strlen(g) != 4 || g[0] < 'A' || g[0] > 'R' || g[1] < 'A' ||
        g[1] > 'R' || g[2] < '0' || g[2] > '9' || g[3] < '0' || g[3] > '9')
        return false;
    if (dbm < 0) dbm = 0;
    if (dbm > 60) dbm = 60;
    memset(msg50, 0, 50);
    bits_put(msg50, 0, 28, n28);
    bits_put(msg50, 28, 15, (uint32_t)((g[0] - 'A') * 1800 + (g[1] - 'A') * 100 + (g[2] - '0') * 10 + (g[3] - '0')));
    bits_put(msg50, 43, 5, (uint32_t)lroundf(0.3f * (float)dbm));
    return true;
}

/* unpack77 for i3=0, n3=6. */
static bool unpack(const uint8_t *m, fst4w_spot_t *s)
{
    int j48 = m[47], j49 = m[48], j50 = m[49];

    s->grid[0] = '\0';
    s->dbm     = -1;
    if (j50 == 1) {                                     /* type 2 */
        uint32_t n28  = bits_get(m, 0, 28), npfx = bits_get(m, 28, 16);
        int      dbm  = (int)lroundf(bits_get(m, 44, 5) * 10.0f / 3.0f);
        char     base[16], fix[4] = "";

        if (dbm < 0 || dbm > 60 || !unpack28(n28, base)) return false;
        if (npfx < NZZZ) {                              /* prefix */
            char cp[4] = "   ";
            int  i     = 2;

            for (; i >= 0; i--) {
                cp[i] = A2[npfx % 36];
                npfx /= 36;
                if (npfx == 0) break;
            }
            snprintf(s->call, sizeof(s->call), "%.3s/%.6s", cp + (i < 0 ? 0 : i), base);
        } else {                                        /* suffix */
            npfx -= NZZZ;
            if (npfx <= 35) {
                fix[0] = A2[npfx];
                fix[1] = '\0';
            } else if (npfx <= 1295) {
                fix[0] = A2[npfx / 36];
                fix[1] = A2[npfx % 36];
                fix[2] = '\0';
            } else if (npfx <= 12959) {
                fix[0] = A2[npfx / 360];
                fix[1] = A2[(npfx / 10) % 36];
                fix[2] = A2[npfx % 10];
                fix[3] = '\0';
            } else {
                return false;
            }
            snprintf(s->call, sizeof(s->call), "%.6s/%.3s", base, fix);
        }
        s->dbm = dbm;
        hash_save(s->call);
        return true;
    }
    if (j49 == 0) {                                     /* type 1 */
        uint32_t n28 = bits_get(m, 0, 28), g = bits_get(m, 28, 15);
        int      dbm = (int)lroundf(bits_get(m, 43, 5) * 10.0f / 3.0f);
        int      j1 = g / 1800, j2 = (g / 100) % 18, j3 = (g / 10) % 10, j4 = g % 10;

        if (dbm < 0 || dbm > 60 || j1 > 17 || !unpack28(n28, s->call)) return false;
        snprintf(s->grid, sizeof(s->grid), "%c%c%c%c", 'A' + j1, 'A' + j2, '0' + j3, '0' + j4);
        s->dbm = dbm;
        hash_save(s->call);
        return true;
    }
    if (j48 == 0) {                                     /* type 3 */
        uint32_t    n22 = bits_get(m, 0, 22), g = bits_get(m, 22, 25);
        const char *c   = hash_find(n22);
        int         j1 = g / (18 * 10 * 10 * 25 * 25), r = g % (18 * 10 * 10 * 25 * 25);
        int         j2 = r / (10 * 10 * 25 * 25), j3, j4, j5, j6;

        r %= 10 * 10 * 25 * 25;
        j3 = r / (10 * 25 * 25);
        r %= 10 * 25 * 25;
        j4 = r / (25 * 25);
        r %= 25 * 25;
        j5 = r / 25;
        j6 = r % 25;
        if (j1 > 17 || j2 > 17 || j5 > 24 || j6 > 24) return false;
        snprintf(s->call, sizeof(s->call), "<%s>", c ? c : "...");
        if (j5 == 24 && j6 == 24)
            snprintf(s->grid, sizeof(s->grid), "%c%c%c%c", 'A' + j1, 'A' + j2, '0' + j3, '0' + j4);
        else
            snprintf(s->grid, sizeof(s->grid), "%c%c%c%c%c%c", 'A' + j1, 'A' + j2, '0' + j3,
                     '0' + j4, 'A' + j5, 'A' + j6);
        return true;
    }
    return false;
}

/* ---- noise baseline (fst4_baseline, pctile, polyfit) ----------------------- */

static int cmp_float(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;

    return x < y ? -1 : x > y;
}

static float pctile(const float *x, int n, int npct)
{
    float *t = malloc(sizeof(float) * (size_t)n);
    float  v;
    int    j;

    if (!t) return x[0];
    memcpy(t, x, sizeof(float) * (size_t)n);
    qsort(t, (size_t)n, sizeof(float), cmp_float);
    j = (int)lround(n * 0.01 * npct);
    if (j < 1) j = 1;
    if (j > n) j = n;
    v = t[j - 1];
    free(t);
    return v;
}

static double det3(double a[3][3])
{
    return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
           a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
           a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
}

/* sbase[ia..ib] from s[ia..ib] (indices into the caller's arrays). */
static bool baseline(const float *s, int ia, int ib, int npct, float *sbase)
{
    int     nlen = (ib - ia + 1) / 8, i0 = (ib - ia + 1) / 2, kz = 0;
    float  *sw   = malloc(sizeof(float) * (size_t)(ib + 1));
    double  x[1000], y[1000], sumx[5] = {0}, sumy[3] = {0}, arr[3][3], a[3], delta;

    if (!sw || nlen < 1) {
        free(sw);
        return false;
    }
    for (int i = ia; i <= ib; i++) sw[i] = 10.0f * log10f(s[i]);
    for (int n = 0; n < 8; n++) {
        int   ja   = ia + n * nlen, jb = ja + nlen - 1;
        float base = pctile(sw + ja, nlen, npct);

        for (int i = ja; i <= jb; i++) {
            if (sw[i] <= base) {
                if (kz < 1000) kz++;
                x[kz - 1] = i - i0;
                y[kz - 1] = sw[i];
            }
        }
    }
    free(sw);
    for (int i = 0; i < kz; i++) {          /* polyfit, nterms 3, mode 0 */
        double xt = 1.0, yt = y[i];

        for (int n = 0; n < 5; n++) {
            sumx[n] += xt;
            xt *= x[i];
        }
        for (int n = 0; n < 3; n++) {
            sumy[n] += yt;
            yt *= x[i];
        }
    }
    for (int j = 0; j < 3; j++)
        for (int k = 0; k < 3; k++) arr[j][k] = sumx[j + k];
    delta = det3(arr);
    if (delta == 0.0) return false;
    for (int l = 0; l < 3; l++) {
        for (int j = 0; j < 3; j++) {
            for (int k = 0; k < 3; k++) arr[j][k] = sumx[j + k];
            arr[j][l] = sumy[j];
        }
        a[l] = det3(arr) / delta;
    }
    for (int i = ia; i <= ib; i++) {
        double t = i - i0;

        sbase[i] = powf(10.0f, (float)((a[0] + t * (a[1] + t * a[2]) + 0.2) / 10.0));
    }
    return true;
}

/* ---- the decoder (fst4_decode) --------------------------------------------- */

typedef struct {
    float fc;       /* frequency: first the CCF peak, then synced */
    float sync;
    int   isbest;
    float base;
} cand_t;

typedef struct {
    float complex *X;       /* big FFT of the slot, N1 bins */
    float complex *c2;      /* one candidate at FS2, NFFT2 samples */
    float complex *tmp;
    fftplan        p2;
    float complex  csync1[8 * NSS], csync2[8 * NSS];
    float complex  ci[4][NSS];
} dec_t;

/* Audio frequency f -> bin of X. */
static int bin_of(double f, double center)
{
    long k = lround((f - center) / DF1);

    k %= N1;
    if (k < 0) k += N1;
    return (int)k;
}

/* fst4_downsample: the slice of X around f0, back to time at FS2. */
static void downsample(dec_t *d, double f0, double center)
{
    double sigbw = 4.0 * BAUD;
    long   i0    = lround(f0 / DF1), ih = lround((f0 + 1.3 * sigbw / 2.0) / DF1);
    int    nbw   = (int)(ih - i0 + 1), k0 = bin_of(f0, center);

    memset(d->tmp, 0, sizeof(float complex) * NFFT2);
    d->tmp[0] = d->X[k0];
    for (int i = 1; i <= nbw && i < NFFT2 / 2; i++) {
        d->tmp[i]         = d->X[(k0 + i) % N1];
        d->tmp[NFFT2 - i] = d->X[(k0 - i + N1) % N1];
    }
    for (int i = 0; i < NFFT2; i++) d->tmp[i] /= NFFT2;
    fft_execute(d->p2);                     /* tmp -> c2, e^{+j}: four2a(...,1,1,1) */
}

/* The sync words at frequency offset f0 (csynct1, csynct2 of sync_fst4),
 * conjugated for the correlation. */
static void sync_tweak(const dec_t *d, float f0, float complex ct1[8 * NSS], float complex ct2[8 * NSS])
{
    double dphi = 2.0 * M_PI * f0 / FS2;

    for (int i = 0; i < 8 * NSS; i++) {
        float complex tw = cexpf(I * (float)fmod(dphi * i, 2.0 * M_PI));

        ct1[i] = conjf(tw * d->csync1[i]);
        ct2[i] = conjf(tw * d->csync2[i]);
    }
}

/* sync_fst4 with ncoh 8: the five sync words, each summed coherently. */
static float sync_power(const dec_t *d, int i0, const float complex *ct1, const float complex *ct2)
{
    const int nz    = 8 * NSS;
    const int at[5] = {i0, i0 + 38 * NSS, i0 + 76 * NSS, i0 + 114 * NSS, i0 + 152 * NSS};
    float     s     = 0.0f;

    for (int g = 0; g < 5; g++) {
        const float complex *cs = (g == 1 || g == 3) ? ct2 : ct1;
        float complex        z  = 0.0f;

        if (g == 0 && at[0] < 1) continue;
        if (g == 4 && at[4] + nz > NFFT2) continue;
        for (int i = 0; i < nz; i++) z += d->c2[at[g] + i] * cs[i];
        s += cabsf(z) / nz;
    }
    return s;
}

/* fst4_sync_search */
static void sync_search(const dec_t *d, float *fcbest, int *isbest)
{
    float sbest = -1e30f, fc1 = 0.0f;
    int   is0 = (int)(1.5 * NSPSEC), ishw = (int)(1.5 * NSPSEC);

    *fcbest = 0.0f;
    *isbest = is0;
    float complex ct1[8 * NSS], ct2[8 * NSS];

    for (int f = -12; f <= 12; f++) {
        float fc = fc1 + 0.1f * (float)BAUD * f;

        sync_tweak(d, fc, ct1, ct2);
        for (int is = is0 - ishw < 1 ? 1 : is0 - ishw; is <= is0 + ishw; is += 4) {
            float s = sync_power(d, is, ct1, ct2);

            if (s > sbest) {
                *fcbest = fc;
                *isbest = is;
                sbest   = s;
            }
        }
    }
    fc1   = *fcbest;
    is0   = *isbest;
    sbest = 0.0f;
    for (int f = -7; f <= 7; f++) {
        float fc = fc1 + 0.02f * (float)BAUD * f;

        sync_tweak(d, fc, ct1, ct2);
        for (int is = is0 - 4 < 1 ? 1 : is0 - 4; is <= is0 + 4; is++) {
            float s = sync_power(d, is, ct1, ct2);

            if (s > sbest) {
                *fcbest = fc;
                *isbest = is;
                sbest   = s;
            }
        }
    }
}

static void normalize(float *b, int n)
{
    double av = 0.0, av2 = 0.0, sig;

    for (int i = 0; i < n; i++) {
        av += b[i];
        av2 += (double)b[i] * b[i];
    }
    av /= n;
    av2 /= n;
    sig = av2 - av * av > 0.0 ? sqrt(av2 - av * av) : sqrt(av2);
    if (sig > 0.0)
        for (int i = 0; i < n; i++) b[i] = (float)(b[i] / sig);
}

/* max over values whose bit `bit` is set, minus max over those where it
 * isn't, for values given as squared magnitudes v[0..n-1]. */
static float bit_metric(const float *v, int n, int bit)
{
    float m1 = 0.0f, m0 = 0.0f;

    for (int i = 0; i < n; i++) {
        if ((i >> bit) & 1) {
            if (v[i] > m1) m1 = v[i];
        } else if (v[i] > m0) {
            m0 = v[i];
        }
    }
    return sqrtf(m1) - sqrtf(m0);
}

/* get_fst4_bitmetrics. Returns false for bad sync. */
static bool bitmetrics(const dec_t *d, const float complex *cd, float bm[4][2 * NN],
                       float s4[NN][4])
{
    static const uint8_t pat1[16] = {0, 0, 0, 1, 1, 0, 1, 1, 0, 1, 0, 0, 1, 1, 1, 0};
    static const uint8_t pat2[16] = {1, 1, 1, 0, 0, 1, 0, 0, 1, 0, 1, 1, 0, 0, 0, 1};
    float complex        cs[NN][4];
    int                  nsync = 0, nq = 0;

    for (int k = 0; k < NN; k++) {
        for (int t = 0; t < 4; t++) {
            float complex z = 0.0f;

            for (int j = 0; j < NSS; j++) z += cd[k * NSS + j] * conjf(d->ci[t][j]);
            cs[k][t] = z;
            s4[k][t] = crealf(z) * crealf(z) + cimagf(z) * cimagf(z);
        }
    }
    for (int k = 0; k < 8; k++) {
        const int pos[5] = {k, k + 38, k + 76, k + 114, k + 152};
        const int want[5] = {isync1[k], isync2[k], isync1[k], isync2[k], isync1[k]};

        for (int g = 0; g < 5; g++) {
            int best = 0;

            for (int t = 1; t < 4; t++) {
                if (s4[pos[g]][t] > s4[pos[g]][best]) best = t;
            }
            nsync += best == want[g];
        }
    }
    if (nsync < 16) return false;

    memset(bm, 0, sizeof(float) * 4 * 2 * NN);
    for (int k = 0; k < NN; k += 8) {
        float complex c1[8][4], c2[4][16], c4[2][256];
        float         v[256];

        for (int m = 0; m < 8; m++) {           /* one symbol */
            for (int n = 0; n < 4; n++) {
                c1[m][n] = cs[k + m][graymap[n]];
                v[n]     = crealf(c1[m][n]) * crealf(c1[m][n]) + cimagf(c1[m][n]) * cimagf(c1[m][n]);
            }
            for (int ib = 0; ib < 2; ib++) bm[0][2 * k + 2 * m + ib] = bit_metric(v, 4, 1 - ib);
        }
        for (int m = 0; m < 4; m++) {           /* two symbols */
            for (int i = 0; i < 4; i++) {
                for (int j = 0; j < 4; j++) {
                    float complex z = c1[2 * m][i] - c1[2 * m + 1][j];

                    c2[m][i * 4 + j] = z;
                    v[i * 4 + j]     = crealf(z) * crealf(z) + cimagf(z) * cimagf(z);
                }
            }
            for (int ib = 0; ib < 4; ib++) bm[1][2 * k + 4 * m + ib] = bit_metric(v, 16, 3 - ib);
        }
        for (int m = 0; m < 2; m++) {           /* four symbols */
            for (int i = 0; i < 16; i++) {
                for (int j = 0; j < 16; j++) {
                    float complex z = c2[2 * m][i] + c2[2 * m + 1][j];

                    c4[m][i * 16 + j] = z;
                    v[i * 16 + j]     = crealf(z) * crealf(z) + cimagf(z) * cimagf(z);
                }
            }
            for (int ib = 0; ib < 8; ib++) bm[2][2 * k + 8 * m + ib] = bit_metric(v, 256, 7 - ib);
        }
        {                                       /* eight symbols: 65536 sums */
            float rowmax[256] = {0}, colmax[256] = {0};

            for (int i = 0; i < 256; i++) {
                for (int j = 0; j < 256; j++) {
                    float complex z = c4[0][i] + c4[1][j];
                    float         p = crealf(z) * crealf(z) + cimagf(z) * cimagf(z);

                    if (p > rowmax[i]) rowmax[i] = p;
                    if (p > colmax[j]) colmax[j] = p;
                }
            }
            /* bits 15..8 select i, 7..0 select j */
            for (int ib = 0; ib < 16; ib++) {
                int bit = 15 - ib;

                bm[3][2 * k + ib] = bit >= 8 ? bit_metric(rowmax, 256, bit - 8)
                                             : bit_metric(colmax, 256, bit);
            }
        }
    }

    for (int i = 0; i < 16; i++) {
        nq += (bm[0][i] >= 0.0f) == pat1[i];
        nq += (bm[0][76 + i] >= 0.0f) == pat2[i];
        nq += (bm[0][152 + i] >= 0.0f) == pat1[i];
        nq += (bm[0][228 + i] >= 0.0f) == pat2[i];
        nq += (bm[0][304 + i] >= 0.0f) == pat1[i];
    }
    if (nq < 46) return false;
    for (int l = 0; l < 4; l++) {
        normalize(bm[l], 2 * NN);
        for (int i = 0; i < 2 * NN; i++) bm[l][i] *= 2.83f;
    }
    return true;
}

static void dec_tables(dec_t *d)
{
    double phi1 = 0.0, phi2 = 0.0;
    int    k    = 0;

    for (int i = 0; i < 8; i++) {
        double dphi1 = 2.0 * M_PI * (isync1[i] - 1.5) / NSS;
        double dphi2 = 2.0 * M_PI * (isync2[i] - 1.5) / NSS;

        for (int j = 0; j < NSS; j++, k++) {
            d->csync1[k] = cexpf(I * (float)phi1);
            d->csync2[k] = cexpf(I * (float)phi2);
            phi1         = fmod(phi1 + dphi1, 2.0 * M_PI);
            phi2         = fmod(phi2 + dphi2, 2.0 * M_PI);
        }
    }
    for (int t = 0; t < 4; t++) {
        double dp = (t - 1.5) * 2.0 * M_PI / NSS, phi = 0.0;

        for (int j = 0; j < NSS; j++) {
            d->ci[t][j] = cexpf(I * (float)phi);
            phi         = fmod(phi + dp, 2.0 * M_PI);
        }
    }
}

int fst4w_decode(const float *re, const float *im, long n, double center,
                 fst4w_spot_fn on_spot, fst4w_stop_fn stop, void *ctx)
{
    const double df2 = BAUD / 2.0;
    const int    nd  = (int)(df2 / DF1), ndh = nd / 2;
    dec_t        d;
    float       *s = NULL, *s2 = NULL, *sbase = NULL;
    cand_t       cand[MAXCAND];
    int          ncand = 0, ndecodes = 0, ia, ib, ina, inb, nnw;
    char         decodes[MAXCAND][40];
    float complex *x = NULL;
    fftplan      p1;

    if (n < N1) return -1;
    memset(&d, 0, sizeof(d));
    x     = malloc(sizeof(float complex) * N1);
    d.X   = malloc(sizeof(float complex) * N1);
    d.c2  = malloc(sizeof(float complex) * NFFT2);
    d.tmp = malloc(sizeof(float complex) * NFFT2);
    nnw   = (int)(2000.0 / df2);                    /* up to 2 kHz */
    s     = calloc((size_t)nnw, sizeof(float));
    s2    = calloc((size_t)nnw, sizeof(float));
    sbase = calloc((size_t)nnw, sizeof(float));
    if (!x || !d.X || !d.c2 || !d.tmp || !s || !s2 || !sbase) {
        ndecodes = -1;
        goto out;
    }
    dec_tables(&d);

    for (long i = 0; i < N1; i++) x[i] = re[i] + I * im[i];
    p1 = fft_create_plan(N1, x, d.X, LIQUID_FFT_FORWARD, 0);
    fft_execute(p1);
    fft_destroy_plan(p1);
    free(x);
    x   = NULL;
    d.p2 = fft_create_plan(NFFT2, d.tmp, d.c2, LIQUID_FFT_BACKWARD, 0);

    /* get_candidates_fst4 */
    ia  = (int)lround((NFQSO + 1.5 * BAUD - NTOL) / df2);
    ib  = (int)lround((NFQSO + 1.5 * BAUD + NTOL) / df2);
    ina = (int)lround(NFA / df2);
    inb = (int)lround(NFB / df2);
    if (ia < ina) ia = ina;
    if (ib > inb) ib = inb;
    for (int i = ina; i <= inb; i++) {
        long j0 = lround(i * df2 / DF1);

        for (long j = j0 - ndh; j <= j0 + ndh; j++) {
            float complex z = d.X[bin_of(j * DF1, center)];

            s[i] += crealf(z) * crealf(z) + cimagf(z) * cimagf(z);
        }
    }
    for (int i = ina; i <= inb; i++) s2[i] = s[i - 3] + s[i - 1] + s[i + 1] + s[i + 3];
    for (int i = 0; i < nnw; i++) sbase[i] = 1.0f;
    if (!baseline(s2, ina + 3, inb - 3, 30, sbase)) goto out;
    for (int i = ina; i <= inb; i++) {
        if (sbase[i] <= 0.0f) goto out;
        s2[i] /= sbase[i];
    }
    while (ncand < MAXCAND) {
        static const float xdb[7] = {0.25f, 0.50f, 0.75f, 1.0f, 0.75f, 0.50f, 0.25f};
        int                ip     = ia;

        for (int i = ia; i <= ib; i++) {
            if (s2[i] > s2[ip]) ip = i;
        }
        float pval = s2[ip];

        if (pval < MINSYNC) break;
        for (int i = -3; i <= 3; i++) {
            int k = ip + 2 * i;

            if (k >= ia && k <= ib) s2[k] = fmaxf(0.0f, s2[k] - 0.9f * pval * xdb[i + 3]);
        }
        cand[ncand].fc   = (float)(df2 * ip);
        cand[ncand].sync = pval;
        cand[ncand].base = sbase[ip];
        ncand++;
    }

    /* sync each, then drop duplicates */
    for (int c = 0; c < ncand; c++) {
        float fcb;
        int   isb;

        if (stop && stop(ctx)) goto out;
        downsample(&d, cand[c].fc, center);
        sync_search(&d, &fcb, &isb);
        cand[c].fc += fcb;
        cand[c].isbest = isb;
    }
    for (int c = 0; c < ncand; c++) {
        if (cand[c].fc <= 0.0f) continue;
        for (int c2 = c + 1; c2 < ncand; c2++) {
            if (cand[c2].fc > 0.0f && fabsf(cand[c2].fc - cand[c].fc) < 0.1f * BAUD &&
                abs(cand[c2].isbest - cand[c].isbest) <= 2)
                cand[c2].fc = -1.0f;
        }
    }

    for (int c = 0; c < ncand; c++) {
        if (cand[c].fc <= 0.0f) continue;
        if (stop && stop(ctx)) break;
        downsample(&d, cand[c].fc, center);

        for (int jit = 0; jit < 3; jit++) {
            static const int off[3] = {0, 1, -1};
            int              is0    = cand[c].isbest + off[jit];
            float            bm[4][2 * NN], s4[NN][4];
            bool             done   = false;

            if (stop && stop(ctx)) goto out;
            if (is0 < 0 || is0 + NN * NSS > NFFT2) continue;
            if (!bitmetrics(&d, d.c2 + is0, bm, s4)) continue;

            for (int itry = 0; itry < 4 && !done; itry++) {
                float        llr[FST4W_LDPC_N];
                uint8_t      m74[FST4W_LDPC_K], cw[FST4W_LDPC_N];
                int          nh, ones = 0, dupe = 0;
                fst4w_spot_t sp;

                if (stop && stop(ctx)) goto out;
                for (int i = 0; i < 60; i++) {
                    llr[i]       = bm[itry][16 + i];
                    llr[60 + i]  = bm[itry][92 + i];
                    llr[120 + i] = bm[itry][168 + i];
                    llr[180 + i] = bm[itry][244 + i];
                }
                nh = fst4w_ldpc_decode(llr, 66, 2, 3, m74, cw);
                if (nh < 0) continue;
                for (int i = 0; i < FST4W_LDPC_N; i++) ones += cw[i];
                if (ones == 0) continue;
                memset(&sp, 0, sizeof(sp));
                if (!unpack(m74, &sp)) continue;

                char text[40];

                snprintf(text, sizeof(text), "%s %s %d", sp.call, sp.grid, sp.dbm);
                for (int i = 0; i < ndecodes; i++) dupe |= strcmp(decodes[i], text) == 0;
                done = true;
                if (dupe) break;
                snprintf(decodes[ndecodes++], sizeof(decodes[0]), "%s", text);

                /* SNR, DT, frequency as WSJT-X reports them */
                uint8_t tones[NN];
                float   xsig = 0.0f, arg;

                tones_from_msg74(m74, tones);
                for (int i = 0; i < NN; i++) xsig += s4[i][tones[i]];
                arg       = FST4W_SNR_CALFAC * xsig / cand[c].base - 1.0f;
                sp.snr_db = arg > 0.0f ? 10.0f * log10f(arg) + 10.0f * log10f(1.46f / 2500.0f) : -99.9f;
                sp.dt_s   = (float)(cand[c].isbest - NSPSEC) / (float)FS2;
                sp.freq_hz = cand[c].fc - 1.5f * (float)BAUD;
                sp.errors  = nh;
                if (on_spot) on_spot(&sp, ctx);
            }
            if (done) break;
        }
    }

out:
    if (d.p2) fft_destroy_plan(d.p2);
    free(x);
    free(d.X);
    free(d.c2);
    free(d.tmp);
    free(s);
    free(s2);
    free(sbase);
    return ndecodes;
}
