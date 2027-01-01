#include "internal.h"

#include <stdlib.h>

NavyLock navy_runtime_lock;
static bool locks_shared;

/** @brief Permanently enable synchronised locking before publishing the first worker. */
void navy_share_locks(void)
{
    // Publish before a new thread can run. Once shared, locks stay shared
    // even after a failed create, the last join or a fork. There is no
    // transition back that could race with a waiter.
    __atomic_store_n(&locks_shared, true, __ATOMIC_RELEASE);
}

/**
 * @brief Wait while a process-private word still matches the observed value.
 * @param address Aligned 32-bit word shared with other threads of this process.
 * @param expected Value observed before deciding to sleep.
 * @param deadline_us Absolute monotonic microseconds, or zero for an unbounded wait.
 * @param cancellable Whether this operation is a cancellation point.
 * @return Zero after a wake or a positive pthread error, including EAGAIN if the value changed.
 * @note The caller must recheck the condition after a wake.
 */
int navy_wait_word(void *address, uint32_t expected, uint64_t deadline_us, bool cancellable)
{
    const NanosFutexWait request = {
        .version = NANOS_THREAD_VERSION,
        .size = sizeof(request),
        .address = (uintptr_t)address,
        .deadline_us = deadline_us,
        .expected = expected,
        .flags = cancellable ? NANOS_FUTEX_CANCELLABLE : 0,
    };
    return -nanos_trap(SYS_futex, (intptr_t)&request, sizeof(request), NANOS_FUTEX_WAIT);
}

/**
 * @brief Wake up to the requested number of waiters after publishing a new word value.
 * @param address Aligned 32-bit word that remains live until the trap returns.
 * @param count Non-negative wake limit. A wake with no waiters is harmless.
 */
void navy_wake_word(void *address, int count)
{
    // Internal futex words are always aligned and alive until the wake.
    if (nanos_trap(SYS_futex, (intptr_t)address, count, NANOS_FUTEX_WAKE) < 0)
    {
        abort();
    }
}

/**
 * @brief Acquire a shared runtime lock, optionally waiting on its state word.
 * @return Zero on acquisition, EBUSY for a failed try or a pthread wait error.
 */
static int acquire_shared_lock(NavyLock *lock, bool wait)
{
    // State 0 is free, 1 is held with no known waiters and 2 means an
    // unlock must attempt a wake. Ownership is acquired by the atomic operation.
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&lock->state, &expected, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
    {
        if (!wait)
        {
            return EBUSY;
        }

        // The slow path keeps the contended state on acquisition. Otherwise
        // unlocking after waking one sleeper could strand all the others.
        while (__atomic_exchange_n(&lock->state, 2, __ATOMIC_ACQUIRE) != 0)
        {
            int error = navy_wait_word(&lock->state, 2, 0, false);
            if (error && error != EAGAIN && error != EINTR)
            {
                return error;
            }
        }
    }

    return 0;
}

/**
 * @brief Account for recursive ownership and protect a mutex against destruction during acquisition.
 * @param lock Runtime lock to acquire.
 * @param wait Whether contention permits sleeping.
 * @param[in,out] users Optional application mutex user count, updated once per outermost acquisition.
 * @return Zero or a positive pthread error.
 */
static int acquire_lock(NavyLock *lock, bool wait, unsigned *users)
{
    bool shared = __atomic_load_n(&locks_shared, __ATOMIC_RELAXED);
    pthread_t self = shared ? pthread_self() : NANOS_INITIAL_TID;

    if (__atomic_load_n(&lock->owner, __ATOMIC_RELAXED) == self)
    {
        if (lock->depth == UINT_MAX)
        {
            return EAGAIN;
        }

        ++lock->depth;
        return 0;
    }

    if (shared)
    {
        // An application mutex may be destroyed when idle. Count each
        // thread once from before it waits until its final wake returns.
        // State alone can be zero between release and a sleeper running.
        if (users)
        {
            __atomic_fetch_add(users, 1, __ATOMIC_RELAXED);
        }

        int error = acquire_shared_lock(lock, wait);
        if (error)
        {
            if (users)
            {
                __atomic_fetch_sub(users, 1, __ATOMIC_RELEASE);
            }

            return error;
        }
    }
    else
    {
        // Record full ownership without an atomic exchange so a lock
        // can span the first pthread_create.
        lock->state = 1;
        if (users)
        {
            *users = 1;
        }
    }

    __atomic_store_n(&lock->owner, self, __ATOMIC_RELAXED);
    lock->depth = 1;
    return 0;
}

/** @brief Try once to acquire a recursive runtime lock and return non-zero on success. */
int navy_try_lock(NavyLock *lock)
{
    return acquire_lock(lock, false, NULL) == 0;
}

/** @brief Acquire a runtime lock, aborting if the internal lock cannot be obtained. */
void navy_lock(NavyLock *lock)
{
    if (acquire_lock(lock, true, NULL))
    {
        abort();
    }
}

/** @brief Release one nesting level and wake a possible waiter on the outermost unlock. */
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

/** @brief Count a mutex user before a potentially blocking acquisition. */
int navy_mutex_lock(NavyMutex *mutex)
{
    return acquire_lock(&mutex->lock, true, &mutex->users);
}

/** @brief Drop the caller's mutex user count only after the final unlock and wake. */
int navy_mutex_unlock(NavyMutex *mutex)
{
    NavyLock *lock = &mutex->lock;
    bool shared = __atomic_load_n(&locks_shared, __ATOMIC_RELAXED);
    pthread_t self = shared ? pthread_self() : NANOS_INITIAL_TID;

    if (__atomic_load_n(&lock->owner, __ATOMIC_RELAXED) != self)
    {
        return EPERM;
    }

    bool last = lock->depth == 1;
    navy_unlock(lock);

    if (last)
    {
        if (shared)
        {
            __atomic_fetch_sub(&mutex->users, 1, __ATOMIC_RELEASE);
        }
        else
        {
            mutex->users = 0;
        }
    }

    return 0;
}

/** @brief Return EBUSY while a thread owns, waits for or is finishing release of the mutex. */
int navy_mutex_destroy(NavyMutex *mutex)
{
    return __atomic_load_n(&mutex->users, __ATOMIC_ACQUIRE) ? EBUSY : 0;
}

/**
 * @brief Spin locks fit directly in Newlib's 32-bit word. A positive TID owns the
 * lock, zero is free and UINT32_MAX means the object has been destroyed.
 */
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

        // A single CPU cannot run the owner while this caller is spinning.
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
