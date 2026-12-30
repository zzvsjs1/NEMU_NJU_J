#include "internal.h"

#include <stdlib.h>

NavyLock navy_runtime_lock;
static bool locks_shared;

void navy_share_locks(void)
{
    /* Publish before a new thread can run. Once shared, locks stay shared
     * even after a failed create, the last join or a fork. There is no
     * transition back that could race with a waiter. */
    __atomic_store_n(&locks_shared, true, __ATOMIC_RELEASE);
}

int navy_wait_word(void *address, uint32_t expected, uint64_t deadline_us, bool cancellable)
{
    const NanosThreadWait request = {
        .version = NANOS_THREAD_VERSION,
        .size = sizeof(request),
        .address = (uintptr_t)address,
        .deadline_us = deadline_us,
        .expected = expected,
        .flags = cancellable ? NANOS_WAIT_CANCELLABLE : 0,
    };
    return -nanos_trap(SYS_thread_wait, (intptr_t)&request, sizeof(request), 0);
}

void navy_wake_word(void *address, int count)
{
    /* Internal futex words are always aligned and alive until the wake. */
    if (nanos_trap(SYS_thread_wake, (intptr_t)address, count, 0) < 0)
    {
        abort();
    }
}

static int acquire_shared_lock(NavyLock *lock, bool wait)
{
    pthread_t self = pthread_self();
    if (__atomic_load_n(&lock->owner, __ATOMIC_RELAXED) == self)
    {
        ++lock->depth;
        return 1;
    }

    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&lock->state, &expected, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
    {
        if (!wait)
        {
            return 0;
        }

        /* The slow path keeps the contended state on acquisition. Otherwise
         * unlocking after waking one sleeper could strand all the others. */
        while (__atomic_exchange_n(&lock->state, 2, __ATOMIC_ACQUIRE) != 0)
        {
            int error = navy_wait_word(&lock->state, 2, 0, false);
            if (error && error != EAGAIN && error != EINTR)
            {
                abort();
            }
        }
    }

    __atomic_store_n(&lock->owner, self, __ATOMIC_RELAXED);
    lock->depth = 1;
    return 1;
}

static int acquire_lock(NavyLock *lock, bool wait)
{
    if (__atomic_load_n(&locks_shared, __ATOMIC_RELAXED))
    {
        return acquire_shared_lock(lock, wait);
    }

    /* Only the initial thread can get here. Record full ownership without
     * an atomic exchange so flockfile can span the first pthread_create. */
    lock->state = 1;
    lock->owner = NANOS_INITIAL_TID;
    ++lock->depth;
    return 1;
}

int navy_try_lock(NavyLock *lock)
{
    return acquire_lock(lock, false);
}

void navy_lock(NavyLock *lock)
{
    acquire_lock(lock, true);
}

void navy_unlock(NavyLock *lock)
{
    if (--lock->depth != 0)
    {
        return;
    }

    __atomic_store_n(&lock->owner, 0, __ATOMIC_RELAXED);
    if (!__atomic_load_n(&locks_shared, __ATOMIC_RELAXED))
    {
        __atomic_store_n(&lock->state, 0, __ATOMIC_RELAXED);
    }
    else if (__atomic_exchange_n(&lock->state, 0, __ATOMIC_RELEASE) == 2)
    {
        navy_wake_word(&lock->state, 1);
    }
}

/* Spin locks fit directly in Newlib's 32-bit word. A positive TID owns the
 * lock, zero is free and UINT32_MAX means the object has been destroyed. */
int pthread_spin_init(pthread_spinlock_t *lock, int shared)
{
    if (!lock || (shared != PTHREAD_PROCESS_PRIVATE && shared != PTHREAD_PROCESS_SHARED))
    {
        return EINVAL;
    }

    if (shared == PTHREAD_PROCESS_SHARED)
    {
        return ENOTSUP;
    }

    __atomic_store_n(lock, 0, __ATOMIC_RELAXED);
    return 0;
}

int pthread_spin_destroy(pthread_spinlock_t *lock)
{
    if (!lock)
    {
        return EINVAL;
    }

    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(lock, &expected, UINT32_MAX, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
    {
        return 0;
    }

    return expected == UINT32_MAX ? EINVAL : EBUSY;
}

int pthread_spin_trylock(pthread_spinlock_t *lock)
{
    if (!lock)
    {
        return EINVAL;
    }

    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(lock, &expected, pthread_self(), false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
    {
        return 0;
    }

    return expected == UINT32_MAX ? EINVAL : EBUSY;
}

int pthread_spin_lock(pthread_spinlock_t *lock)
{
    int error;
    while ((error = pthread_spin_trylock(lock)) == EBUSY)
    {
        if (__atomic_load_n(lock, __ATOMIC_RELAXED) == pthread_self())
        {
            return EDEADLK;
        }

        /* A single CPU cannot run the owner while this caller is spinning. */
        pthread_yield();
    }

    return error;
}

int pthread_spin_unlock(pthread_spinlock_t *lock)
{
    if (!lock)
    {
        return EINVAL;
    }

    uint32_t owner = pthread_self();
    if (__atomic_compare_exchange_n(lock, &owner, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
    {
        return 0;
    }

    return owner == UINT32_MAX ? EINVAL : EPERM;
}
