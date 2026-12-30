#include "test.h"

#include <navy/pthread_clock.h>
#include <stdbool.h>
#include "nanos_syscall_abi.h"
#include "nanos_thread_abi.h"
#include "syscall.h"

enum LockMode
{
    MUTEX,
    READER,
    WRITER
};

struct Attempt
{
    enum LockMode mode;
    bool timed;
    bool delayed;
    uint64_t deadline;
    uint32_t queued;
    uint32_t resume;
    int result;
};

static _Thread_local struct Attempt *active;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;

int __real_navy_wait_word(void *address, uint32_t expected, uint64_t deadline, bool cancellable);
intptr_t __real__syscall_(intptr_t type, intptr_t id, intptr_t destination, intptr_t arg);

intptr_t __wrap__syscall_(intptr_t type, intptr_t id, intptr_t destination, intptr_t arg)
{
    if (!active || !active->delayed || type != SYS_clock_gettime)
        return __real__syscall_(type, id, destination, arg);

    /* The caller is descheduled for two seconds just after its first
     * trap. Uptime 10 coincides with the last signed 32-bit second.
     * The deadline crosses January 2038 and unlock sees uptime 12. */
    if (id == NANOS_CLOCK_PAIR)
    {
        CHECK(arg == sizeof(NanosClockPair));
        *(NanosClockPair *)destination = (NanosClockPair){.monotonic_us = 10000000, .realtime_us = INT32_MAX * UINT64_C(1000000)};
    }
    else
    {
        CHECK(id == CLOCK_REALTIME || id == CLOCK_MONOTONIC);
        CHECK(arg == (sizeof(long) == 4 ? NANOS_TIME64 : 0));
        *(struct timespec *)destination = (struct timespec){.tv_sec = id == CLOCK_REALTIME ? INT32_MAX : 12};
    }

    return 0;
}

int __wrap_navy_wait_word(void *address, uint32_t expected, uint64_t deadline, bool cancellable)
{
    /* Normally pause after real expiry. In the simulated schedule, stop
     * just before entering the kernel so unlock must decide whether the
     * deadline passed. Metadata contention uses a nonzero expected word. */
    if (active && expected == 0 && !cancellable)
    {
        if (active->timed)
        {
            active->deadline = deadline;
            int error = active->delayed ? EAGAIN : __real_navy_wait_word(address, expected, deadline, cancellable);
            CHECK(active->delayed || error == ETIMEDOUT);
            __atomic_store_n(&active->queued, 1, __ATOMIC_RELEASE);
            while (!__atomic_load_n(&active->resume, __ATOMIC_ACQUIRE))
            {
                sched_yield();
            }

            return error;
        }

        __atomic_store_n(&active->queued, 1, __ATOMIC_RELEASE);
    }

    return __real_navy_wait_word(address, expected, deadline, cancellable);
}

static void *contend(void *argument)
{
    struct Attempt *attempt = argument;
    const struct timespec past = {0};
    active = attempt;
    switch (attempt->mode)
    {
    case MUTEX:
        if (attempt->delayed)
            attempt->result = pthread_mutex_timedlock(&mutex, &(struct timespec){.tv_sec = INT32_MAX + INT64_C(1)});
        else
            attempt->result = attempt->timed ? pthread_mutex_clocklock(&mutex, CLOCK_MONOTONIC, &past) : pthread_mutex_lock(&mutex);

        break;
    case READER:
        attempt->result = attempt->timed ? pthread_rwlock_clockrdlock(&rwlock, CLOCK_MONOTONIC, &past) : pthread_rwlock_rdlock(&rwlock);
        break;
    case WRITER:
        attempt->result = attempt->timed ? pthread_rwlock_clockwrlock(&rwlock, CLOCK_MONOTONIC, &past) : pthread_rwlock_wrlock(&rwlock);
        break;
    }

    active = NULL;
    if (!attempt->result)
    {
        CHECK((attempt->mode == MUTEX ? pthread_mutex_unlock(&mutex) : pthread_rwlock_unlock(&rwlock)) == 0);
    }

    return NULL;
}

static void check_handoff(enum LockMode first, enum LockMode second, bool delayed)
{
    struct Attempt attempts[] = {{.mode = first, .timed = true, .delayed = delayed}, {.mode = second}};
    pthread_t threads[2];
    CHECK((first == MUTEX ? pthread_mutex_lock(&mutex) : pthread_rwlock_wrlock(&rwlock)) == 0);
    for (unsigned i = 0; i < 2; ++i)
    {
        CHECK(pthread_create(&threads[i], NULL, contend, &attempts[i]) == 0);
        while (!__atomic_load_n(&attempts[i].queued, __ATOMIC_ACQUIRE))
        {
            sched_yield();
        }
    }

    active = delayed ? &attempts[0] : NULL;
    CHECK((first == MUTEX ? pthread_mutex_unlock(&mutex) : pthread_rwlock_unlock(&rwlock)) == 0);
    active = NULL;
    __atomic_store_n(&attempts[0].resume, 1, __ATOMIC_RELEASE);
    CHECK(pthread_join(threads[0], NULL) == 0 && pthread_join(threads[1], NULL) == 0);
    CHECK(attempts[0].result == ETIMEDOUT && attempts[1].result == 0);
    CHECK(!delayed || attempts[0].deadline == 11000000);
}

void test_handoff(void)
{
    check_handoff(MUTEX, MUTEX, true);
    check_handoff(MUTEX, MUTEX, false);
    check_handoff(READER, WRITER, false);
    check_handoff(WRITER, READER, false);
    CHECK(pthread_mutex_destroy(&mutex) == 0 && pthread_rwlock_destroy(&rwlock) == 0);
}
