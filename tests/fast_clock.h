/* test_wspr_worker.cpp: the worker's clock and timed wait are the test's. */
#pragma once
#include <pthread.h>
#include <time.h>

int test_clock_gettime(clockid_t clk, struct timespec *ts);
int test_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *until);
#define clock_gettime          test_clock_gettime
#define pthread_cond_timedwait test_cond_timedwait
