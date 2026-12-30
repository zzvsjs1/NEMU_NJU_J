#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "test.h"

#include <poll.h>
#include "nanos_thread_abi.h"
#include "syscall_trap.h"

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t condition = PTHREAD_COND_INITIALIZER;
static pthread_barrier_t barrier;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_t target;
static int attempts;
static int pipefd[2];
static int order;

enum cancellation_point
{
    CONDITION,
    READ,
    POLL,
    SLEEP,
    JOIN,
    ONCE,
    DEFERRED
};

static void record(void *arg)
{
    order = order * 10 + (int)(uintptr_t)arg;
}

static void unlock(void *arg)
{
    /* Cancellation inside cond_wait must reacquire the application mutex
     * before the first cleanup handler runs. */
    CHECK(pthread_mutex_unlock(arg) == 0);
}

static void retry_initialisation(void)
{
    if (++attempts == 1)
    {
        CHECK(pthread_cancel(pthread_self()) == 0);
        pthread_testcancel();
        CHECK(0);
    }
}

static void *cancel_worker(void *arg)
{
    enum cancellation_point point = (uintptr_t)arg;
    pthread_cleanup_push(record, (void *)1);
    pthread_cleanup_push(record, (void *)2);

    if (point == CONDITION)
    {
        CHECK(pthread_mutex_lock(&mutex) == 0);
        pthread_cleanup_push(unlock, &mutex);
        barrier_wait(&barrier);
        for (;;)
        {
            CHECK(pthread_cond_wait(&condition, &mutex) == 0);
        }

        pthread_cleanup_pop(1);
    }
    else if (point == DEFERRED)
    {
        int old;
        CHECK(pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, NULL) == ENOTSUP);
        CHECK(pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old) == 0 && old == PTHREAD_CANCEL_ENABLE);
        barrier_wait(&barrier);
        barrier_wait(&barrier);
        pthread_testcancel();
        CHECK(poll(NULL, 0, 0) == 0);
        CHECK(pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old) == 0 && old == PTHREAD_CANCEL_DISABLE);
        order = 3;
        /* An immediately ready cancellation point must honour the pending
         * request too, even though it never enters a kernel wait queue. */
        poll(NULL, 0, 0);
    }
    else if (point == ONCE)
    {
        pthread_once(&once, retry_initialisation);
    }
    else
    {
        char c;
        barrier_wait(&barrier);
        switch (point)
        {
        case READ:
            read(pipefd[0], &c, 1);
            break;
        case POLL:
            poll(&(struct pollfd){.fd = pipefd[0], .events = POLLIN}, 1, -1);
            break;
        case SLEEP:
            nanosleep(&(struct timespec){.tv_sec = 60}, NULL);
            break;
        case JOIN:
            pthread_join(target, NULL);
            break;
        default:
            CHECK(0);
        }
    }

    pthread_cleanup_pop(0);
    pthread_cleanup_pop(0);
    CHECK(0);
    return NULL;
}

static void *join_target(void *arg)
{
    char c;
    CHECK(read(pipefd[0], &c, 1) == 1 && c == 'x');
    return arg;
}

static pthread_cond_t registered = PTHREAD_COND_INITIALIZER;
static unsigned waiting;

static void *await_signal(void *arg)
{
    CHECK(pthread_mutex_lock(&mutex) == 0);
    pthread_cleanup_push(unlock, &mutex);
    ++waiting;
    CHECK(pthread_cond_signal(&registered) == 0);
    struct timespec deadline;
    CHECK(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
    deadline.tv_sec += 3;
    CHECK(pthread_cond_timedwait(&condition, &mutex, &deadline) == 0);
    pthread_testcancel();
    pthread_cleanup_pop(1);
    return arg;
}

static void race_signal_and_cancel(void)
{
    pthread_t threads[2];
    for (unsigned i = 0; i < 2; ++i)
    {
        CHECK(pthread_create(&threads[i], NULL, await_signal, &threads[i]) == 0);
        CHECK(pthread_mutex_lock(&mutex) == 0);
        while (waiting <= i)
        {
            CHECK(pthread_cond_wait(&registered, &mutex) == 0);
        }

        CHECK(pthread_mutex_unlock(&mutex) == 0);
    }

    /* Both waiters have released mutex. The surviving waiter must see
     * this one signal even if the first waiter has not yet handled cancel. */
    CHECK(pthread_mutex_lock(&mutex) == 0);
    CHECK(pthread_cancel(threads[0]) == 0);
    CHECK(pthread_cond_signal(&condition) == 0);
    CHECK(pthread_mutex_unlock(&mutex) == 0);
    void *result;
    CHECK(pthread_join(threads[0], &result) == 0 && result == PTHREAD_CANCELED);
    CHECK(pthread_join(threads[1], &result) == 0 && result == &threads[1]);
    CHECK(pthread_cond_destroy(&registered) == 0);
}

static void *bind_before_pthread(void *arg)
{
    static _Thread_local volatile uint32_t flag;
    int old;
    CHECK(nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_BIND, (intptr_t)&flag, sizeof(flag)) == 0);
    CHECK(pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old) == 0 && old == PTHREAD_CANCEL_ENABLE);
    CHECK(flag == NANOS_CANCEL_DISABLE);
    CHECK(nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_ENABLE, 0, 0) == NANOS_CANCEL_DISABLE);
    CHECK(pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old) == 0 && old == PTHREAD_CANCEL_ENABLE);
    return arg;
}

void test_cancellation(void)
{
    /* Direct callers and pthreads must see the same cancellation state. */
    int old;
    CHECK(nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_DISABLE, 0, 0) == NANOS_CANCEL_ENABLE);
    CHECK(pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old) == 0 && old == PTHREAD_CANCEL_DISABLE);
    CHECK(pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old) == 0 && old == PTHREAD_CANCEL_ENABLE);
    CHECK(nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_ENABLE, 0, 0) == NANOS_CANCEL_DISABLE);

    /* The kernel may retain a reference only to this thread's static TLS.
     * A second binding must never redirect raw setters away from pthread. */
    static _Thread_local uint32_t other;
    CHECK(nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_BIND, (intptr_t)&old, sizeof(old)) == -EFAULT);
    CHECK(nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_BIND, (intptr_t)&other + 1, sizeof(other)) == -EINVAL);
    CHECK(nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_BIND, (intptr_t)&other, 1) == -EINVAL);
    CHECK(nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_BIND, (intptr_t)&other, sizeof(other)) == -EBUSY);
    CHECK(pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old) == 0 && old == PTHREAD_CANCEL_ENABLE);

    pthread_t bound;
    CHECK(pthread_create(&bound, NULL, bind_before_pthread, NULL) == 0);
    CHECK(pthread_join(bound, NULL) == 0);

    char name[16];
    CHECK(pthread_getname_np(pthread_self(), name, sizeof(name)) == ENOTSUP);
    CHECK(pthread_setname_np(pthread_self(), "worker") == ENOTSUP);
    pthread_cleanup_push_defer_np(record, (void *)8);
    pthread_cleanup_pop_restore_np(1);
    CHECK(order == 8);

    CHECK(pipe(pipefd) == 0 && pthread_barrier_init(&barrier, NULL, 2) == 0);
    CHECK(pthread_create(&target, NULL, join_target, &target) == 0);
    for (int i = CONDITION; i <= DEFERRED; ++i)
    {
        pthread_t thread;
        order = 0;
        CHECK(pthread_create(&thread, NULL, cancel_worker, (void *)(uintptr_t)i) == 0);
        if (i != ONCE)
        {
            barrier_wait(&barrier);
            if (i == CONDITION)
            {
                CHECK(pthread_mutex_lock(&mutex) == 0);
            }

            CHECK(pthread_cancel(thread) == 0);
            if (i == CONDITION)
            {
                CHECK(pthread_mutex_unlock(&mutex) == 0);
            }

            if (i == DEFERRED)
            {
                barrier_wait(&barrier);
            }
        }

        void *result;
        CHECK(pthread_join(thread, &result) == 0 && result == PTHREAD_CANCELED);
        CHECK(order == (i == DEFERRED ? 321 : 21));
    }

    CHECK(pthread_once(&once, retry_initialisation) == 0 && attempts == 2);
    CHECK(write(pipefd[1], "x", 1) == 1);
    void *result;
    CHECK(pthread_join(target, &result) == 0 && result == &target);
    CHECK(close(pipefd[0]) == 0 && close(pipefd[1]) == 0);
    race_signal_and_cancel();
    CHECK(pthread_cond_destroy(&condition) == 0 && pthread_mutex_destroy(&mutex) == 0);
    CHECK(pthread_barrier_destroy(&barrier) == 0);
    puts("THREAD-TEST deferred cancellation cleanup once retry PASS");
}
