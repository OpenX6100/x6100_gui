/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  FST4W receiver (src/fst4w_*.c): its encoder against WSJT-X's, and
 *  signals through the WSPR worker's baseband into the decoder.
 *
 *  The reference bits and tones come from WSJT-X's own simulator,
 *  fst4sim (lib/fst4/fst4sim.f90, 2.7, built for the purpose), with
 *  "fst4sim <message> 120 1500 0 0 0 1 -20 T". The signals here are
 *  plain 4-FSK (WSJT-X shapes the tones, which doesn't matter for the
 *  decoder) with noise from a fixed seed, so the test always gives the
 *  same result.
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <cstring>
#include <random>
#include <string>
#include <vector>

extern "C" {
#include "fst4w_decode.h"
#include "fst4w_ldpc.h"
#include "wspr_demod.h"
}

namespace {

struct Ref {
    const char *msg, *bits, *crc, *tones;
};

const Ref refs[] = {
    {"SP2KMO JO92 23", "11001110101011010110011101011000101000111000011100",
     "100110001001111101000000",
     "0132102320233321131211303302301203130323103201122100012312032123113320213012013210"
     "233302211332210311202230112110122310320123223022002003012130033012012301321023"},
    {"PJ4/K1ABC 37", "00001001101111011110001101011000000101000000010111",
     "100010110001101011110100",
     "0132102300313221230211300110001123032023103201133221030033210020321213011133013210"
     "231111212123321013130200102021232310320130130012001111232113131000012301321023"},
    {"<PJ4/K1ABC> FK52UD", "01010110101110001000100010111111101111011111011010",
     "000100101100011111110001",
     "0132102311133230303032223221221330103223103201012220102003300121130220323310013210"
     "231010131013212201221220222001112310320112132221002201013131122010110101321023"},
};

void bits(const char *s, uint8_t *out, int n)
{
    for (int i = 0; i < n; i++) out[i] = (uint8_t)(s[i] - '0');
}

std::vector<fst4w_spot_t> spots;

void on_spot(const fst4w_spot_t *s, void *) { spots.push_back(*s); }

/* One slot: the signals' tones at their audio frequencies (lowest tone)
 * starting 1 s + dt into it, as 12 kHz audio with noise, through the
 * worker's baseband into the decoder. snr in 2500 Hz, as WSJT-X's. */
struct Sig {
    const uint8_t *tones;
    double         f, dt, snr;
};

int decode(const std::vector<Sig> &sigs, unsigned seed)
{
    const int          fs = 12000, nsps = 8200, n = 120 * fs;
    std::vector<float> a(n, 0.0f);
    std::mt19937       rng(seed);
    std::normal_distribution<float> noise(0.0f, 1.0f);

    for (const Sig &s : sigs) {
        /* fst4sim: sig = sqrt(2 * 2500 / 6000) * 10^(snr/20), unit noise */
        double amp = std::sqrt(2.0 * 2500.0 / 6000.0) * std::pow(10.0, s.snr / 20.0);
        double phi = 0.0;
        long   i0  = std::lround((1.0 + s.dt) * fs);

        for (int k = 0; k < FST4W_SYMBOLS; k++) {
            double f = s.f + s.tones[k] * (double)fs / nsps;

            for (int j = 0; j < nsps; j++) {
                long i = i0 + (long)k * nsps + j;

                if (i >= 0 && i < n) a[i] += (float)(amp * std::sin(phi));
                phi += 2.0 * M_PI * f / fs;
            }
            phi = std::fmod(phi, 2.0 * M_PI);
        }
    }
    for (float &x : a) x = (x + noise(rng)) * 0.01f;

    wspr_bb_t          bb;
    std::vector<float> re(45100), im(45100);

    wspr_bb_init(&bb, 1500.0);
    long nb = wspr_bb_process(&bb, a.data(), n, re.data(), im.data(), (long)re.size());

    spots.clear();
    return fst4w_decode(re.data(), im.data(), nb, 1500.0, on_spot, nullptr, nullptr);
}

} // namespace

TEST_CASE("FST4W CRC and tones as WSJT-X's", "[fst4w]")
{
    for (const Ref &r : refs) {
        uint8_t m50[50], m74[74], crc[24], tones[FST4W_SYMBOLS];

        INFO(r.msg);
        REQUIRE(std::strlen(r.tones) == FST4W_SYMBOLS);
        bits(r.bits, m50, 50);
        bits(r.crc, crc, 24);
        fst4w_add_crc(m50, m74);
        CHECK(std::memcmp(m74 + 50, crc, 24) == 0);
        CHECK(fst4w_crc24(m74, 74) == 0);
        fst4w_tones(m50, tones);
        for (int i = 0; i < FST4W_SYMBOLS; i++) {
            INFO("tone " << i);
            CHECK((int)tones[i] == r.tones[i] - '0');
        }
    }
}

TEST_CASE("FST4W packs a type 1 message as WSJT-X", "[fst4w]")
{
    uint8_t m50[50], want[50];

    REQUIRE(fst4w_pack_type1("SP2KMO", "JO92", 23, m50));
    bits(refs[0].bits, want, 50);
    CHECK(std::memcmp(m50, want, 50) == 0);
    CHECK_FALSE(fst4w_pack_type1("SP2KMO/P", "JO92", 23, m50));
    CHECK_FALSE(fst4w_pack_type1("SP2KMO", "ZZ99", 23, m50));
}

TEST_CASE("FST4W decodes types 1, 2 and 3 through the WSPR baseband", "[fst4w]")
{
    uint8_t t[3][FST4W_SYMBOLS];

    for (int i = 0; i < 3; i++) {
        uint8_t m50[50];

        bits(refs[i].bits, m50, 50);
        fst4w_tones(m50, t[i]);
    }

    /* type 2 first: type 3's hash names the call heard in it */
    REQUIRE(decode({{t[1], 1480.0, 0.4, -20.0}}, 1) == 1);
    CHECK(std::string(spots[0].call) == "PJ4/K1ABC");
    CHECK(spots[0].dbm == 37);

    REQUIRE(decode({{t[2], 1520.0, -0.3, -20.0}}, 2) == 1);
    CHECK(std::string(spots[0].call) == "<PJ4/K1ABC>");
    CHECK(std::string(spots[0].grid) == "FK52UD");
    CHECK(spots[0].dbm == -1);

    REQUIRE(decode({{t[0], 1450.0, 0.2, -24.0}}, 3) == 1);
    CHECK(std::string(spots[0].call) == "SP2KMO");
    CHECK(std::string(spots[0].grid) == "JO92");
    CHECK(spots[0].dbm == 23);
    CHECK_THAT(spots[0].freq_hz, Catch::Matchers::WithinAbs(1450.0, 0.2));
    CHECK_THAT(spots[0].dt_s, Catch::Matchers::WithinAbs(0.2, 0.1));
    CHECK_THAT(spots[0].snr_db, Catch::Matchers::WithinAbs(-24.0, 2.0));
}

TEST_CASE("FST4W decodes three signals in one slot, and nothing in noise", "[fst4w]")
{
    uint8_t t[3][FST4W_SYMBOLS];

    for (int i = 0; i < 3; i++) {
        uint8_t m50[50];

        bits(refs[i].bits, m50, 50);
        fst4w_tones(m50, t[i]);
    }
    CHECK(decode({{t[0], 1420.0, 0.0, -22.0}, {t[1], 1500.0, 0.5, -26.0}, {t[2], 1580.0, 1.0, -28.0}}, 4) == 3);
    CHECK(decode({}, 5) == 0);
    CHECK(decode({}, 6) == 0);
}
