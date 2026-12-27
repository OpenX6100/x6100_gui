/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  The WSPR worker's slots (src/wspr_worker.c) when the FST4W decode runs
 *  into the next slot: its spots keep their own slot, and the slot ends
 *  once, after them, also when the next slot is a transmission.
 *
 *  The decoders and the baseband are stubs. The worker is compiled with
 *  clock_gettime and pthread_cond_timedwait replaced by the ones here
 *  (CMakeLists.txt), so that its clock runs SPEED times faster.
 */
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include "wspr_worker.h"

extern "C" {
#include "fst4w_decode.h"
#include "wspr_demod.h"
#include "wspr_spec.h"
}

static const double  SPEED = 25.0;
static const int64_t SLOT0 = 1800000000;    /* a slot's start */

static double real_s() {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static double t_start;      /* real time at which the fake clock showed clock_from */
static double clock_from;

static double fake_s() { return clock_from + (real_s() - t_start) * SPEED; }
static void   sleep_until(double fake) {
    while (fake_s() < fake) usleep(1000);
}

/* What the FST4W stub does: one spot at once, one at late_until. */
static double            late_until;
static std::atomic<bool> stopped_early;

extern "C" {
int test_clock_gettime(clockid_t, struct timespec *ts) {
    double t    = fake_s();
    ts->tv_sec  = (time_t)t;
    ts->tv_nsec = (long)((t - (double)ts->tv_sec) * 1e9);
    return 0;
}

int test_cond_timedwait(pthread_cond_t *, pthread_mutex_t *m, const struct timespec *) {
    pthread_mutex_unlock(m);
    usleep(2000);
    pthread_mutex_lock(m);
    return 0;
}

int  wspr_bb_init(wspr_bb_t *, double) { return 0; }
long wspr_bb_process(wspr_bb_t *, const float *, long n, float *re, float *im, long max) {
    long k = n / 32 < max ? n / 32 : max;
    memset(re, 0, sizeof(float) * (size_t)k);
    memset(im, 0, sizeof(float) * (size_t)k);
    return k;
}
int wspr_demod_decode_all(const float *, const float *, long, double, double, int, wspr_decode_cb fn, wspr_stop_fn,
                          void *ctx) {
    wspr_candidate_t c;
    memset(&c, 0, sizeof(c));
    fn(&c, "WSPR1", "JO92", 23, 0, ctx);
    return 1;
}
int  wspr_spec_init(wspr_spec_t *) { return -1; }
void wspr_spec_free(wspr_spec_t *) {}
void wspr_spec_reset(wspr_spec_t *) {}
void wspr_spec_process(wspr_spec_t *, const float *, const float *, long, wspr_spec_cb, void *) {}

int fst4w_decode(const float *, const float *, long, double, fst4w_spot_fn on_spot, fst4w_stop_fn stop, void *ctx) {
    fst4w_spot_t s;
    memset(&s, 0, sizeof(s));
    strcpy(s.call, "EARLY");
    on_spot(&s, ctx);
    while (fake_s() < late_until) {
        if (stop(ctx)) {
            stopped_early = true;
            return 1;
        }
        usleep(1000);
    }
    strcpy(s.call, "LATE");
    on_spot(&s, ctx);
    return 2;
}
}

struct Event {
    std::string what;
    int64_t     slot;
};
static std::mutex         ev_mux;
static std::vector<Event> events;
static bool               transmit;

static void add(const char *what, int64_t slot) {
    std::lock_guard<std::mutex> l(ev_mux);
    events.push_back({what, slot});
}
static void on_spot(const wspr_spot_t *s, void *) { add(s->callsign, s->slot); }
static void on_slot_end(int64_t slot, void *) {
    if (slot >= SLOT0) add("end", slot);    /* not the one the window opened in */
}
static void on_tick(bool tx_window, float, void *) {
    /* A transmission holds the worker's thread, as wspr_app.c's does. */
    if (tx_window && transmit && fake_s() > SLOT0 + 120) {
        add("tx", 0);
        sleep_until(SLOT0 + 120 + 112);
    }
}

/* Run from just before SLOT0 to `until`, feeding audio at the clock's pace. */
static std::vector<Event> run(double until) {
    wspr_worker_cb_t cb;
    memset(&cb, 0, sizeof(cb));
    cb.on_spot     = on_spot;
    cb.on_slot_end = on_slot_end;
    cb.on_tick     = on_tick;

    events.clear();
    stopped_early    = false;
    clock_from       = SLOT0 - 3;
    t_start          = real_s();
    wspr_worker_t *w = wspr_worker_create(WSPR_DEMOD_RATE, 1500, &cb);
    REQUIRE(w);
    REQUIRE(wspr_worker_start(w) == 0);

    static float audio[512];
    double       fed = 0;
    while (fake_s() < until) {
        /* a little fast, so that a late start of the thread isn't short */
        while (fed < (fake_s() - clock_from) * WSPR_DEMOD_RATE * 1.02) {
            wspr_worker_feed(w, 512, audio);
            fed += 512;
        }
        usleep(1000);
    }
    wspr_worker_destroy(w);
    return events;
}

static void check(const std::vector<Event> &ev, const std::vector<Event> &want) {
    std::string a, b;
    for (auto &e : ev) a += e.what + "@" + std::to_string(e.slot ? e.slot - SLOT0 : 0) + " ";
    for (auto &e : want) b += e.what + "@" + std::to_string(e.slot ? e.slot - SLOT0 : 0) + " ";
    CHECK(a == b);
}

TEST_CASE("A late FST4W decode: its spots keep their slot, which ends after them", "[wspr_worker]") {
    transmit   = false;
    late_until = SLOT0 + 120 + 10;
    check(run(SLOT0 + 120 + 20),
          {{"WSPR1", SLOT0}, {"EARLY", SLOT0}, {"LATE", SLOT0}, {"end", SLOT0}});
}

TEST_CASE("A transmission in the next slot: the late spots still have theirs", "[wspr_worker]") {
    transmit   = true;
    late_until = SLOT0 + 120 + 10;
    auto ev    = run(SLOT0 + 120 + 113.5);
    check(ev, {{"WSPR1", SLOT0}, {"EARLY", SLOT0}, {"tx", 0}, {"LATE", SLOT0}, {"end", SLOT0}});
}

TEST_CASE("Closing the window during the decode ends the slot once, at once", "[wspr_worker]") {
    transmit   = false;
    late_until = SLOT0 + 120 + 40;
    check(run(SLOT0 + 120 + 5), {{"WSPR1", SLOT0}, {"EARLY", SLOT0}, {"end", SLOT0}});
    CHECK(stopped_early);
}
