#ifndef NAVY_THREAD_TEST_H
#define NAVY_THREAD_TEST_H

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define CHECK(expr) \
    do \
    { \
        if (!(expr)) \
        { \
            fprintf(stderr, "THREAD-TEST FAIL %s line %d %s\n", __FILE__, __LINE__, #expr); \
            _exit(1); \
        } \
    } while (0)

static inline void barrier_wait(pthread_barrier_t *barrier)
{
    int result = pthread_barrier_wait(barrier);
    CHECK(result == 0 || result == PTHREAD_BARRIER_SERIAL_THREAD);
}

void test_sync(void);
void test_cancellation(void);
void test_fork(const char *program);
void test_libc(void);
void test_handoff(void);

#endif
