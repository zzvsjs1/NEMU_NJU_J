#include "internal.h"
#include "../nanos_abi.h"

#include <navy/pthread_clock.h>
#include <stdlib.h>

_Static_assert(PTHREAD_MUTEX_INITIALIZER == UINT32_MAX && PTHREAD_COND_INITIALIZER == UINT32_MAX && PTHREAD_RWLOCK_INITIALIZER == UINT32_MAX,
               "unexpected Newlib static initializer");

typedef enum
{
    FREE,
    MUTEX,
    CONDITION,
    RWLOCK,
    BARRIER
} Kind;

typedef struct Waiter
{
    struct Waiter *next;
    uint32_t ready;
    int error;
    pthread_t thread;
    bool writer;
    uint64_t deadline;
    uint64_t ticket;
    uint64_t signal_limit;
} Waiter;

typedef struct
{
    Waiter *head;
    Waiter *tail;
} Queue;

typedef struct
{
    uint32_t handle;
    uint8_t kind;
    bool implicit;
    Queue queue;

    union
    {
        struct
        {
            pthread_t owner;
            unsigned depth;
            unsigned condition_waits;
            int type;
        } mutex;

        struct
        {
            clockid_t clock;
            uint64_t last_ticket;
        } condition;

        struct
        {
            pthread_t writer;
            unsigned readers;
        } rwlock;

        struct
        {
            unsigned required;
            unsigned arrived;
        } barrier;
    };
} Object;

/* Newlib uses 32-bit handles even on RV64. Grow the table in fixed chunks
 * so waiters keep valid queue addresses, and reuse slots until process exit.
 * The handle stride stays constant across growth to preserve generations. */
enum
{
    CHUNK_SIZE = 128
};

_Static_assert(NAVY_SYNC_LIMIT % CHUNK_SIZE == 0, "sync table needs whole chunks");

static Object *chunks[NAVY_SYNC_LIMIT / CHUNK_SIZE];
static unsigned capacity;
static unsigned cursor;

static Object *object_at(unsigned index)
{
    return &chunks[index / CHUNK_SIZE][index % CHUNK_SIZE];
}

static int grow_table(void)
{
    unsigned start = capacity;
    if (start == NAVY_SYNC_LIMIT)
    {
        return EAGAIN;
    }

    /* fork takes the allocator lock before the runtime lock. Avoid the
     * reverse order here, and publish exactly one chunk if growers race. */
    navy_unlock(&navy_runtime_lock);
    int saved_errno = errno;
    Object *chunk = calloc(CHUNK_SIZE, sizeof(Object));
    errno = saved_errno;
    navy_lock(&navy_runtime_lock);

    if (capacity != start)
    {
        navy_unlock(&navy_runtime_lock);
        free(chunk);
        navy_lock(&navy_runtime_lock);
        return 0;
    }

    if (!chunk)
    {
        return EAGAIN;
    }

    chunks[start / CHUNK_SIZE] = chunk;
    cursor = start;
    capacity += CHUNK_SIZE;
    return 0;
}

static Object *reserve_slot(void)
{
    for (unsigned n = 0; n < capacity; ++n)
    {
        unsigned i = cursor++ % capacity;
        Object *object = object_at(i);
        /* Retire a slot before its handle could wrap or collide with
         * UINT32_MAX, which denotes an unbound static initializer. */
        if (object->kind == FREE && object->handle < UINT32_MAX - NAVY_SYNC_LIMIT)
        {
            uint32_t previous = object->handle ? object->handle : i;
            *object = (Object){.handle = previous + NAVY_SYNC_LIMIT};
            return object;
        }
    }

    return NULL;
}

/* All object state and queues are protected by navy_runtime_lock. The lock
 * is never held while sleeping on an object, running callbacks or allocating. */
static int allocate(uint32_t *handle, Kind kind, unsigned option, bool implicit)
{
    if (!handle)
    {
        return EINVAL;
    }

    Object *object = reserve_slot();
    while (!object)
    {
        int error = grow_table();
        /* The first user of a static initializer may have been another
         * thread while we were outside the lock. Use its existing slot. */
        if (implicit && *handle != UINT32_MAX)
        {
            return 0;
        }

        if (error)
        {
            return error;
        }

        object = reserve_slot();
    }

    object->kind = kind;
    object->implicit = implicit;
    switch (kind)
    {
    case MUTEX:
        object->mutex.type = option;
        break;
    case CONDITION:
        object->condition.clock = option;
        break;
    case BARRIER:
        object->barrier.required = option;
        break;
    default:
        break;
    }

    *handle = object->handle;
    return 0;
}

static int initialise(uint32_t *handle, Kind kind, unsigned option)
{
    navy_lock(&navy_runtime_lock);
    int error = allocate(handle, kind, option, false);
    navy_unlock(&navy_runtime_lock);
    return error;
}

static Object *lookup(uint32_t handle, Kind kind)
{
    unsigned index = handle % NAVY_SYNC_LIMIT;
    if (index >= capacity)
    {
        return NULL;
    }

    Object *object = object_at(index);
    return object->handle == handle && object->kind == kind ? object : NULL;
}

static int resolve(uint32_t *handle, Kind kind, Object **result)
{
    if (!handle)
    {
        return EINVAL;
    }

    if (*handle == UINT32_MAX && kind != BARRIER)
    {
        unsigned option = kind == CONDITION ? CLOCK_REALTIME : PTHREAD_MUTEX_DEFAULT;
        int error = allocate(handle, kind, option, true);
        if (error)
        {
            return error;
        }
    }

    *result = lookup(*handle, kind);
    return *result ? 0 : EINVAL;
}

static bool busy(const Object *object)
{
    return object->queue.head || (object->kind == MUTEX && (object->mutex.owner || object->mutex.condition_waits)) ||
           (object->kind == RWLOCK && (object->rwlock.writer || object->rwlock.readers));
}

static void release_idle_lock(uint32_t *handle, Object *object)
{
    /* libstdc++ may give std::mutex and std::shared_mutex trivial destructors.
     * Restore the static initializer when their default lock has no references.
     * A condition waiter still owns a reference while its mutex is unlocked. */
    if (object->implicit && !busy(object))
    {
        object->kind = FREE;
        *handle = UINT32_MAX;
    }
}

static int destroy(uint32_t *handle, Kind kind)
{
    if (!handle)
    {
        return EINVAL;
    }

    navy_lock(&navy_runtime_lock);
    if (*handle == UINT32_MAX && kind != BARRIER)
    {
        *handle = 0;
        navy_unlock(&navy_runtime_lock);
        return 0;
    }

    Object *object = lookup(*handle, kind);
    int error = 0;
    if (!object)
    {
        error = EINVAL;
    }
    else if (busy(object))
    {
        error = EBUSY;
    }
    else
    {
        object->kind = FREE;
        *handle = 0;
    }

    navy_unlock(&navy_runtime_lock);
    return error;
}

void navy_sync_after_fork(void)
{
    /* The copied queues refer to vanished siblings' stacks. Discard links
     * without inspecting their memory. Application-owned locks retain their
     * owners, allowing paired prepare/child handlers to release them. */
    for (unsigned i = 0; i < capacity; ++i)
    {
        Object *object = object_at(i);
        if (object->kind == FREE)
        {
            continue;
        }

        object->queue = (Queue){0};
        if (object->kind == MUTEX)
        {
            object->mutex.condition_waits = 0;
        }
        else if (object->kind == BARRIER)
        {
            object->barrier.arrived = 0;
        }
    }
}

static void enqueue(Queue *queue, Waiter *waiter)
{
    if (queue->tail)
    {
        queue->tail->next = waiter;
    }
    else
    {
        queue->head = waiter;
    }

    queue->tail = waiter;
}

static void unlink_waiter(Queue *queue, Waiter *waiter)
{
    Waiter *previous = NULL;
    for (Waiter *node = queue->head; node != waiter; node = node->next)
    {
        previous = node;
    }

    if (previous)
    {
        previous->next = waiter->next;
    }
    else
    {
        queue->head = waiter->next;
    }

    if (waiter == queue->tail)
    {
        queue->tail = previous;
    }
}

static void wake_first(Queue *queue)
{
    Waiter *waiter = queue->head;
    unlink_waiter(queue, waiter);
    waiter->ready = 1;
    /* Complete the syscall before allowing the owner to leave its stack
     * frame. The woken thread must reacquire navy_runtime_lock first. */
    navy_wake_word(&waiter->ready, 1);
}

static int await(Queue *queue, Waiter *waiter, bool cancellable)
{
    for (;;)
    {
        navy_unlock(&navy_runtime_lock);
        int error = navy_wait_word(&waiter->ready, 0, waiter->deadline, cancellable);
        navy_lock(&navy_runtime_lock);

        /* A signaller that ran before kernel registration changed ready, so
         * compare-and-sleep returns EAGAIN. Once ready, the queue may already
         * belong to a different generation and must not be accessed again. */
        if (waiter->ready)
        {
            return waiter->error;
        }

        if (error && error != EAGAIN && error != EINTR)
        {
            unlink_waiter(queue, waiter);
            return error;
        }
    }
}

static uint64_t time_us(const struct timespec *time)
{
    /* Round upwards, saturating deadlines larger than the kernel clock.
     * Zero means infinite to the kernel, even for a time in the past. */
    if (time->tv_sec < 0)
    {
        return 1;
    }

    uint64_t fraction = (time->tv_nsec + 999) / 1000;
    if ((uint64_t)time->tv_sec > (UINT64_MAX - fraction) / 1000000)
    {
        return UINT64_MAX;
    }

    uint64_t us = (uint64_t)time->tv_sec * 1000000 + fraction;
    return us ? us : 1;
}

static int make_deadline(clockid_t clock, const struct timespec *absolute, uint64_t *deadline)
{
    if ((clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME) || !absolute || absolute->tv_nsec < 0 || absolute->tv_nsec >= 1000000000)
    {
        return EINVAL;
    }

    *deadline = time_us(absolute);
    if (clock == CLOCK_MONOTONIC)
    {
        return 0;
    }

    /* A scheduling delay between separate clock reads would be added to
     * every remaining timeout and could grant an already expired lock. */
    NanosClockPair sample;
    int error = -_syscall_(SYS_clock_gettime, NANOS_CLOCK_PAIR, (intptr_t)&sample, sizeof(sample));
    if (error)
    {
        return error;
    }

    uint64_t remaining = *deadline > sample.realtime_us ? *deadline - sample.realtime_us : 0;
    uint64_t base = sample.monotonic_us ? sample.monotonic_us : 1;
    *deadline = remaining > UINT64_MAX - base ? UINT64_MAX : base + remaining;
    return 0;
}

static int queue_lock(Queue *queue, bool writer, uint64_t deadline)
{
    Waiter waiter = {.thread = pthread_self(), .writer = writer, .deadline = deadline};
    enqueue(queue, &waiter);
    return await(queue, &waiter, false);
}

static Waiter *next_lock_waiter(Queue *queue)
{
    /* A kernel timeout only makes the waiter runnable. Unlock can acquire
     * the metadata lock before that thread gets a chance to unlink itself.
     * Settle the timeout here so an expired caller cannot receive ownership
     * or stop the next eligible waiter from making progress. */
    while (queue->head && queue->head->deadline)
    {
        struct timespec now;
        int error = -_syscall_(SYS_clock_gettime, CLOCK_MONOTONIC, (intptr_t)&now, NAVY_CLOCK_LAYOUT);
        if (!error && time_us(&now) < queue->head->deadline)
        {
            break;
        }

        queue->head->error = error ? error : ETIMEDOUT;
        wake_first(queue);
    }

    return queue->head;
}

int pthread_mutex_init(pthread_mutex_t *mutex, const pthread_mutexattr_t *attr)
{
    if (attr && !attr->is_initialized)
    {
        return EINVAL;
    }

    return initialise(mutex, MUTEX, attr ? attr->type : PTHREAD_MUTEX_DEFAULT);
}

int pthread_mutex_destroy(pthread_mutex_t *mutex)
{
    return destroy(mutex, MUTEX);
}

static int take_mutex(Object *object, bool try_only, uint64_t deadline)
{
    pthread_t self = pthread_self();
    if (!object->mutex.owner)
    {
        object->mutex.owner = self;
        object->mutex.depth = 1;
        return 0;
    }

    if (object->mutex.owner == self && object->mutex.type == PTHREAD_MUTEX_RECURSIVE)
    {
        if (object->mutex.depth == UINT_MAX)
        {
            return EAGAIN;
        }

        ++object->mutex.depth;
        return 0;
    }

    if (try_only)
    {
        return EBUSY;
    }

    if (object->mutex.owner == self && object->mutex.type == PTHREAD_MUTEX_ERRORCHECK)
    {
        return EDEADLK;
    }

    return queue_lock(&object->queue, false, deadline);
}

static void release_mutex(Object *object)
{
    if (--object->mutex.depth)
    {
        return;
    }

    /* Assign ownership before waking a waiter. A later trylock cannot
     * steal a grant while the selected thread is waiting for CPU time. */
    Waiter *next = next_lock_waiter(&object->queue);
    if (next)
    {
        object->mutex.owner = next->thread;
        object->mutex.depth = 1;
        wake_first(&object->queue);
    }
    else
    {
        object->mutex.owner = 0;
    }
}

static int lock_mutex(pthread_mutex_t *mutex, bool try_only, uint64_t deadline)
{
    navy_lock(&navy_runtime_lock);
    Object *object;
    int error = resolve(mutex, MUTEX, &object);
    if (!error)
    {
        error = take_mutex(object, try_only, deadline);
    }

    navy_unlock(&navy_runtime_lock);
    return error;
}

int pthread_mutex_lock(pthread_mutex_t *mutex)
{
    return lock_mutex(mutex, false, 0);
}

int pthread_mutex_trylock(pthread_mutex_t *mutex)
{
    return lock_mutex(mutex, true, 0);
}

int pthread_mutex_timedlock(pthread_mutex_t *mutex, const struct timespec *absolute)
{
    return pthread_mutex_clocklock(mutex, CLOCK_REALTIME, absolute);
}

int pthread_mutex_clocklock(pthread_mutex_t *mutex, clockid_t clock, const struct timespec *absolute)
{
    uint64_t deadline;
    int error = make_deadline(clock, absolute, &deadline);
    return error ? error : lock_mutex(mutex, false, deadline);
}

int pthread_mutex_unlock(pthread_mutex_t *mutex)
{
    navy_lock(&navy_runtime_lock);
    Object *object;
    int error = resolve(mutex, MUTEX, &object);
    if (!error)
    {
        if (object->mutex.owner != pthread_self())
        {
            error = EPERM;
        }
        else
        {
            release_mutex(object);
        }

        release_idle_lock(mutex, object);
    }

    navy_unlock(&navy_runtime_lock);
    return error;
}

int pthread_cond_init(pthread_cond_t *cond, const pthread_condattr_t *attr)
{
    if (attr && !attr->is_initialized)
    {
        return EINVAL;
    }

    return initialise(cond, CONDITION, attr ? attr->clock : CLOCK_REALTIME);
}

int pthread_cond_destroy(pthread_cond_t *cond)
{
    return destroy(cond, CONDITION);
}

static void signal_one(Object *object, uint64_t limit)
{
    Waiter *first = object->queue.head;
    if (first && first->ticket <= limit)
    {
        first->signal_limit = limit;
        wake_first(&object->queue);
    }
}

static int signal_condition(pthread_cond_t *cond, bool all)
{
    navy_lock(&navy_runtime_lock);
    /* The static initializer cannot have any waiters. Signalling it must
     * succeed even when every backing slot is occupied by another object. */
    if (cond && *cond == UINT32_MAX)
    {
        navy_unlock(&navy_runtime_lock);
        return 0;
    }

    Object *object;
    int error = resolve(cond, CONDITION, &object);
    if (!error)
    {
        if (all)
        {
            while (object->queue.head)
            {
                wake_first(&object->queue);
            }
        }
        else
        {
            signal_one(object, object->condition.last_ticket);
        }
    }

    navy_unlock(&navy_runtime_lock);
    return error;
}

int pthread_cond_signal(pthread_cond_t *cond)
{
    return signal_condition(cond, false);
}

int pthread_cond_broadcast(pthread_cond_t *cond)
{
    return signal_condition(cond, true);
}

static int wait_condition(pthread_cond_t *cond, pthread_mutex_t *mutex, const clockid_t *clock, const struct timespec *absolute)
{
    navy_lock(&navy_runtime_lock);
    Object *condition;
    Object *lock;
    uint64_t deadline = 0;
    int error = resolve(cond, CONDITION, &condition);
    if (!error)
    {
        error = resolve(mutex, MUTEX, &lock);
    }

    if (!error && lock->mutex.owner != pthread_self())
    {
        error = EPERM;
    }

    if (!error && absolute)
    {
        error = make_deadline(clock ? *clock : condition->condition.clock, absolute, &deadline);
    }

    if (error)
    {
        navy_unlock(&navy_runtime_lock);
        return error;
    }

    /* Register the private stack node before unlocking the application
     * mutex, under the same lock used by signal/broadcast. No signaller can
     * observe the release without also finding the waiter. The kernel's
     * compare-and-sleep closes the remaining gap before the actual sleep. */
    uint32_t handle = condition->handle;
    Waiter waiter = {.deadline = deadline, .ticket = ++condition->condition.last_ticket};
    enqueue(&condition->queue, &waiter);
    ++lock->mutex.condition_waits;
    release_mutex(lock);
    error = await(&condition->queue, &waiter, true);

    bool cancelled = error == ECANCELED || navy_cancel_pending();
    if (cancelled && waiter.signal_limit)
    {
        /* A single signal raced with cancellation. Pass it to a waiter that
         * was already present at signal time, never to a later arrival or to
         * a new condition occupying the same slot. Broadcast needs no handoff. */
        Object *original = lookup(handle, CONDITION);
        if (original)
        {
            signal_one(original, waiter.signal_limit);
        }
    }

    int lock_error = take_mutex(lock, false, 0);
    --lock->mutex.condition_waits;
    navy_unlock(&navy_runtime_lock);

    if (lock_error)
    {
        return lock_error;
    }

    if (cancelled)
    {
        pthread_exit(PTHREAD_CANCELED);
    }

    return error;
}

int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
    return wait_condition(cond, mutex, NULL, NULL);
}

int pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *absolute)
{
    return absolute ? wait_condition(cond, mutex, NULL, absolute) : EINVAL;
}

int pthread_cond_clockwait(pthread_cond_t *cond, pthread_mutex_t *mutex, clockid_t clock, const struct timespec *absolute)
{
    return absolute ? wait_condition(cond, mutex, &clock, absolute) : EINVAL;
}

int pthread_rwlock_init(pthread_rwlock_t *lock, const pthread_rwlockattr_t *attr)
{
    if (attr && !attr->is_initialized)
    {
        return EINVAL;
    }

    return initialise(lock, RWLOCK, 0);
}

int pthread_rwlock_destroy(pthread_rwlock_t *lock)
{
    return destroy(lock, RWLOCK);
}

static int take_rwlock(Object *object, bool writer, bool try_only, uint64_t deadline)
{
    if (!object->rwlock.writer)
    {
        /* A reader may take another read lock even with writers waiting. */
        if (!writer)
        {
            if (object->rwlock.readers == UINT_MAX)
            {
                return EAGAIN;
            }

            ++object->rwlock.readers;
            return 0;
        }

        if (!object->rwlock.readers)
        {
            object->rwlock.writer = pthread_self();
            return 0;
        }
    }

    if (try_only)
    {
        return EBUSY;
    }

    if (object->rwlock.writer == pthread_self())
    {
        return EDEADLK;
    }

    return queue_lock(&object->queue, writer, deadline);
}

static int lock_rwlock(pthread_rwlock_t *lock, bool writer, bool try_only, uint64_t deadline)
{
    navy_lock(&navy_runtime_lock);
    Object *object;
    int error = resolve(lock, RWLOCK, &object);
    if (!error)
    {
        error = take_rwlock(object, writer, try_only, deadline);
    }

    navy_unlock(&navy_runtime_lock);
    return error;
}

int pthread_rwlock_rdlock(pthread_rwlock_t *lock)
{
    return lock_rwlock(lock, false, false, 0);
}

int pthread_rwlock_wrlock(pthread_rwlock_t *lock)
{
    return lock_rwlock(lock, true, false, 0);
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t *lock)
{
    return lock_rwlock(lock, false, true, 0);
}

int pthread_rwlock_trywrlock(pthread_rwlock_t *lock)
{
    return lock_rwlock(lock, true, true, 0);
}

int pthread_rwlock_timedrdlock(pthread_rwlock_t *lock, const struct timespec *absolute)
{
    return pthread_rwlock_clockrdlock(lock, CLOCK_REALTIME, absolute);
}

int pthread_rwlock_clockrdlock(pthread_rwlock_t *lock, clockid_t clock, const struct timespec *absolute)
{
    uint64_t deadline;
    int error = make_deadline(clock, absolute, &deadline);
    return error ? error : lock_rwlock(lock, false, false, deadline);
}

int pthread_rwlock_timedwrlock(pthread_rwlock_t *lock, const struct timespec *absolute)
{
    return pthread_rwlock_clockwrlock(lock, CLOCK_REALTIME, absolute);
}

int pthread_rwlock_clockwrlock(pthread_rwlock_t *lock, clockid_t clock, const struct timespec *absolute)
{
    uint64_t deadline;
    int error = make_deadline(clock, absolute, &deadline);
    return error ? error : lock_rwlock(lock, true, false, deadline);
}

static int release_rwlock(Object *object)
{
    if (object->rwlock.writer == pthread_self())
    {
        object->rwlock.writer = 0;
    }
    else if (object->rwlock.readers)
    {
        if (--object->rwlock.readers)
        {
            return 0;
        }
    }
    else
    {
        return EPERM;
    }

    Queue *queue = &object->queue;
    Waiter *next = next_lock_waiter(queue);
    if (next && next->writer)
    {
        object->rwlock.writer = next->thread;
        wake_first(queue);
    }
    else
    {
        while (next && !next->writer)
        {
            ++object->rwlock.readers;
            wake_first(queue);
            next = next_lock_waiter(queue);
        }
    }

    return 0;
}

int pthread_rwlock_unlock(pthread_rwlock_t *lock)
{
    navy_lock(&navy_runtime_lock);
    Object *object;
    int error = resolve(lock, RWLOCK, &object);
    if (!error)
    {
        error = release_rwlock(object);
        release_idle_lock(lock, object);
    }

    navy_unlock(&navy_runtime_lock);
    return error;
}

int pthread_barrier_init(pthread_barrier_t *barrier, const pthread_barrierattr_t *attr, unsigned count)
{
    if (!count || (attr && !attr->is_initialized))
    {
        return EINVAL;
    }

    return initialise(barrier, BARRIER, count);
}

int pthread_barrier_destroy(pthread_barrier_t *barrier)
{
    return destroy(barrier, BARRIER);
}

int pthread_barrier_wait(pthread_barrier_t *barrier)
{
    navy_lock(&navy_runtime_lock);
    Object *object;
    int error = resolve(barrier, BARRIER, &object);
    if (!error)
    {
        if (++object->barrier.arrived == object->barrier.required)
        {
            /* Remove the whole cohort before another round can start. Each
             * waiter observes its own completion flag, even if a fast thread
             * immediately enters the same barrier again. */
            object->barrier.arrived = 0;
            while (object->queue.head)
            {
                wake_first(&object->queue);
            }

            error = PTHREAD_BARRIER_SERIAL_THREAD;
        }
        else
        {
            Waiter waiter = {0};
            enqueue(&object->queue, &waiter);
            error = await(&object->queue, &waiter, false);
            if (error)
            {
                --object->barrier.arrived;
            }
        }
    }

    navy_unlock(&navy_runtime_lock);
    return error;
}
