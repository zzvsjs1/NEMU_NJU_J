#include "test.h"
#include "pthread/internal.h"

#include <navy/pthread_clock.h>
#include <string.h>
#include <sys/mman.h>

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;
static pthread_barrier_t phase;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int once_calls;
static int counter;
static int serial_count;
static int readers;
static FILE *stream;

static pthread_spinlock_t spin;
static unsigned protected_value;

static pthread_barrier_t cycle_broken;
static pthread_t unclaimed;

static void *join_next(void *arg)
{
    barrier_wait(&phase);
    pthread_t next = *(pthread_t *)arg;
    void *depth;
    int result = pthread_join(next, &depth);
    if (result == EDEADLK)
    {
        /* The rejected edge leaves exactly one thread for the parent to
         * join. The two accepted joins can now finish in reverse order. */
        unclaimed = next;
        barrier_wait(&cycle_broken);
        return (void *)(uintptr_t)1;
    }

    CHECK(result == 0);
    return (void *)((uintptr_t)depth + 1);
}

static void test_join_cycle(void)
{
    pthread_t members[3];
    CHECK(pthread_barrier_init(&phase, NULL, 4) == 0);
    CHECK(pthread_barrier_init(&cycle_broken, NULL, 2) == 0);
    for (unsigned i = 0; i < 3; ++i)
    {
        CHECK(pthread_create(&members[i], NULL, join_next, &members[(i + 1) % 3]) == 0);
    }

    /* Publish all handles before any worker tries to join its neighbour. */
    barrier_wait(&phase);
    barrier_wait(&cycle_broken);
    void *depth;
    CHECK(pthread_join(unclaimed, &depth) == 0 && (uintptr_t)depth == 3);
    CHECK(pthread_barrier_destroy(&cycle_broken) == 0 && pthread_barrier_destroy(&phase) == 0);
}

static void *spin_worker(void *arg)
{
    CHECK(pthread_spin_trylock(&spin) == EBUSY);
    barrier_wait(&phase);
    CHECK(pthread_spin_lock(&spin) == 0 && protected_value == 1);
    ++protected_value;
    CHECK(pthread_spin_unlock(&spin) == 0);
    return arg;
}

static void test_spin(void)
{
    pthread_t worker;
    CHECK(pthread_spin_init(&spin, PTHREAD_PROCESS_SHARED) == ENOTSUP);
    CHECK(pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE) == 0);
    CHECK(pthread_barrier_init(&phase, NULL, 2) == 0);
    CHECK(pthread_spin_lock(&spin) == 0 && pthread_spin_destroy(&spin) == EBUSY);
    CHECK(pthread_create(&worker, NULL, spin_worker, NULL) == 0);
    barrier_wait(&phase);
    ++protected_value;
    CHECK(pthread_spin_unlock(&spin) == 0);
    CHECK(pthread_join(worker, NULL) == 0 && protected_value == 2);
    CHECK(pthread_barrier_destroy(&phase) == 0 && pthread_spin_destroy(&spin) == 0);
}

static void *check_lock_deadlines(void *arg)
{
    const struct timespec past = {0};
    CHECK(pthread_mutex_timedlock(&mutex, &past) == ETIMEDOUT);
    CHECK(pthread_mutex_clocklock(&mutex, CLOCK_MONOTONIC, &past) == ETIMEDOUT);
    CHECK(pthread_rwlock_clockrdlock(&rwlock, CLOCK_MONOTONIC, &past) == ETIMEDOUT);
    CHECK(pthread_rwlock_clockwrlock(&rwlock, CLOCK_REALTIME, &past) == ETIMEDOUT);
    CHECK(pthread_rwlock_timedrdlock(&rwlock, &past) == ETIMEDOUT);
    return arg;
}

static void test_deadlines(void)
{
    pthread_t worker;
    CHECK(pthread_mutex_lock(&mutex) == 0 && pthread_rwlock_wrlock(&rwlock) == 0);
    CHECK(pthread_create(&worker, NULL, check_lock_deadlines, NULL) == 0);
    CHECK(pthread_join(worker, NULL) == 0);
    CHECK(pthread_rwlock_unlock(&rwlock) == 0);
    CHECK(pthread_cond_clockwait(&changed, &mutex, CLOCK_MONOTONIC, &(struct timespec){0}) == ETIMEDOUT);
    CHECK(pthread_cond_clockwait(&changed, &mutex, (clockid_t)-1, &(struct timespec){0}) == EINVAL);
    CHECK(pthread_mutex_unlock(&mutex) == 0);
}

static void initialise(void)
{
    ++once_calls;
}

static void *compete(void *arg)
{
    int id = (int)(uintptr_t)arg;
    CHECK(pthread_once(&once, initialise) == 0 && once_calls == 1);
    CHECK(ftrylockfile(stream) != 0);
    CHECK(pthread_rwlock_rdlock(&rwlock) == 0);
    CHECK(pthread_mutex_lock(&mutex) == 0);
    ++readers;
    CHECK(pthread_cond_signal(&changed) == 0);
    CHECK(pthread_mutex_unlock(&mutex) == 0);
    barrier_wait(&phase);
    CHECK(pthread_rwlock_unlock(&rwlock) == 0);

    /* The upper word and the following argument both matter on ILP32.
     * Treating %llu as %lu can also misalign the remaining arguments. */
    char record[40];
    const unsigned long long value = 12345678901ULL + id;
    unsigned long long parsed = 0;
    int writer = -1;
    CHECK(snprintf(record, sizeof(record), "%llu %d", value, id) > 0);
    CHECK(sscanf(record, "%llu %d", &parsed, &writer) == 2);
    CHECK(parsed == value && writer == id);

    for (int i = 0; i < 80; ++i)
    {
        size_t size = 47u + 11u * i;
        char *p = malloc(size);
        CHECK(p);
        memset(p, id, size);
        CHECK(pthread_mutex_lock(&mutex) == 0);
        int before = counter;
        if (i % 20 == 0)
        {
            CHECK(sched_yield() == 0);
        }

        counter = before + 1;
        CHECK(pthread_mutex_unlock(&mutex) == 0);
        p = realloc(p, size + 16);
        CHECK(p && p[0] == id && p[size - 1] == id);
        free(p);

        CHECK(fprintf(stream, "%c%02d\n", 'A' + id, i) == 4);
        if (i % 20 == 0)
        {
            int result = pthread_barrier_wait(&phase);
            if (result == PTHREAD_BARRIER_SERIAL_THREAD)
            {
                __atomic_fetch_add(&serial_count, 1, __ATOMIC_RELAXED);
            }
            else
            {
                CHECK(result == 0);
            }
        }
    }

    return NULL;
}

static void test_competition(void)
{
    int fd = memfd_create("threads", 0);
    CHECK(fd >= 0);
    stream = fdopen(fd, "w+");
    CHECK(stream);

    pthread_t threads[3];
    CHECK(pthread_barrier_init(&phase, NULL, 4) == 0);
    flockfile(stream);
    CHECK(ftrylockfile(stream) == 0);
    funlockfile(stream);
    for (unsigned i = 0; i < 3; ++i)
    {
        CHECK(pthread_create(&threads[i], NULL, compete, (void *)(uintptr_t)i) == 0);
    }

    CHECK(pthread_mutex_lock(&mutex) == 0);
    while (readers != 3)
    {
        CHECK(pthread_cond_wait(&changed, &mutex) == 0);
    }

    CHECK(pthread_mutex_unlock(&mutex) == 0);
    CHECK(pthread_rwlock_trywrlock(&rwlock) == EBUSY);
    CHECK(pthread_rwlock_timedwrlock(&rwlock, &(struct timespec){0}) == ETIMEDOUT);
    funlockfile(stream);
    barrier_wait(&phase);
    CHECK(pthread_rwlock_wrlock(&rwlock) == 0);
    CHECK(pthread_rwlock_tryrdlock(&rwlock) == EBUSY);
    CHECK(pthread_rwlock_unlock(&rwlock) == 0);

    for (unsigned round = 0; round < 4; ++round)
    {
        int result = pthread_barrier_wait(&phase);
        if (result == PTHREAD_BARRIER_SERIAL_THREAD)
        {
            __atomic_fetch_add(&serial_count, 1, __ATOMIC_RELAXED);
        }
        else
        {
            CHECK(result == 0);
        }
    }

    for (unsigned i = 0; i < 3; ++i)
    {
        CHECK(pthread_join(threads[i], NULL) == 0);
    }

    CHECK(serial_count == 4 && once_calls == 1 && counter == 240);
    CHECK(pthread_barrier_destroy(&phase) == 0 && pthread_rwlock_destroy(&rwlock) == 0);
    CHECK(fflush(stream) == 0 && lseek(fd, 0, SEEK_SET) == 0);

    char records[960];
    int next[3] = {0};
    CHECK(read(fd, records, sizeof(records)) == sizeof(records));
    for (unsigned i = 0; i < sizeof(records); i += 4)
    {
        int writer = records[i] - 'A';
        CHECK(writer >= 0 && writer < 3 && records[i + 3] == '\n');
        CHECK(records[i + 1] == '0' + next[writer] / 10 && records[i + 2] == '0' + next[writer] % 10);
        ++next[writer];
    }

    CHECK(next[0] == 80 && next[1] == 80 && next[2] == 80);
    CHECK(fclose(stream) == 0);
}

static int ready;
static int phase_number;

static void *await_change(void *arg)
{
    CHECK(pthread_mutex_lock(&mutex) == 0);
    ++ready;
    CHECK(pthread_cond_broadcast(&changed) == 0);
    while (phase_number == 0)
    {
        CHECK(pthread_cond_wait(&changed, &mutex) == 0);
    }

    CHECK(pthread_mutex_unlock(&mutex) == 0);
    return arg;
}

static void test_object_limit(void)
{
    /* Exhaust the per-process table independently of thread allocation.
     * A failed creation must leave each live lock intact and reusable. */
    static pthread_mutex_t locks[NAVY_SYNC_LIMIT];
    unsigned count = 0;
    while (count < sizeof(locks) / sizeof(locks[0]))
    {
        int result = pthread_mutex_init(&locks[count], NULL);
        if (result)
        {
            CHECK(result == EAGAIN);
            break;
        }

        ++count;
    }

    /* Only the caller's condition and its mutex were live on entry. */
    CHECK(count + 2 == NAVY_SYNC_LIMIT);
    pthread_mutex_t spare;
    CHECK(pthread_mutex_init(&spare, NULL) == EAGAIN);
    pthread_mutex_t stale = locks[0];
    CHECK(pthread_mutex_destroy(&locks[0]) == 0 && pthread_mutex_init(&locks[0], NULL) == 0);
    CHECK(pthread_mutex_trylock(&stale) == EINVAL && pthread_mutex_init(&spare, NULL) == EAGAIN);
    pthread_cond_t idle = PTHREAD_COND_INITIALIZER;
    CHECK(pthread_cond_signal(&idle) == 0 && pthread_cond_broadcast(&idle) == 0 && pthread_cond_destroy(&idle) == 0);

    for (unsigned i = 0; i < count; ++i)
    {
        CHECK(pthread_mutex_lock(&locks[i]) == 0);
    }

    for (unsigned i = 0; i < count; ++i)
    {
        CHECK(pthread_mutex_unlock(&locks[i]) == 0);
        CHECK(pthread_mutex_destroy(&locks[i]) == 0);
    }
}

static void test_condition(void)
{
    pthread_t a, b;
    CHECK(pthread_create(&a, NULL, await_change, NULL) == 0);
    CHECK(pthread_create(&b, NULL, await_change, NULL) == 0);
    CHECK(pthread_mutex_lock(&mutex) == 0);
    while (ready < 2)
    {
        CHECK(pthread_cond_wait(&changed, &mutex) == 0);
    }

    /* Grow the table with two live waiters. The condition queue and the
     * mutex they must reacquire have to survive every expansion. */
    test_object_limit();
    CHECK(pthread_cond_destroy(&changed) == EBUSY);
    phase_number = 1;
    CHECK(pthread_cond_broadcast(&changed) == 0);
    CHECK(pthread_mutex_unlock(&mutex) == 0);
    CHECK(pthread_join(a, NULL) == 0 && pthread_join(b, NULL) == 0);
    CHECK(pthread_cond_destroy(&changed) == 0);

    pthread_condattr_t attr;
    CHECK(pthread_condattr_init(&attr) == 0);
    CHECK(pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0);
    CHECK(pthread_cond_init(&changed, &attr) == 0 && pthread_condattr_destroy(&attr) == 0);
    CHECK(pthread_mutex_lock(&mutex) == 0);
    struct timespec deadline;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &deadline) == 0);
    deadline.tv_nsec += 2000000;
    if (deadline.tv_nsec >= 1000000000)
    {
        ++deadline.tv_sec;
        deadline.tv_nsec -= 1000000000;
    }

    CHECK(pthread_cond_timedwait(&changed, &mutex, &deadline) == ETIMEDOUT);
    struct timespec after;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &after) == 0);
    CHECK(after.tv_sec > deadline.tv_sec || (after.tv_sec == deadline.tv_sec && after.tv_nsec >= deadline.tv_nsec));
    deadline.tv_nsec = 1000000000;
    CHECK(pthread_cond_timedwait(&changed, &mutex, &deadline) == EINVAL);
    CHECK(pthread_mutex_trylock(&mutex) == EBUSY && pthread_mutex_unlock(&mutex) == 0);
    CHECK(pthread_cond_destroy(&changed) == 0 && pthread_mutex_destroy(&mutex) == 0);
}

static void test_mutex_types(void)
{
    pthread_mutexattr_t attr;
    CHECK(pthread_mutexattr_init(&attr) == 0);
    CHECK(pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED) == ENOTSUP);
    CHECK(pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE) == 0);
    CHECK(pthread_mutex_init(&mutex, &attr) == 0);
    CHECK(pthread_mutex_lock(&mutex) == 0 && pthread_mutex_trylock(&mutex) == 0);
    CHECK(pthread_mutex_unlock(&mutex) == 0 && pthread_mutex_destroy(&mutex) == EBUSY);
    CHECK(pthread_mutex_unlock(&mutex) == 0 && pthread_mutex_destroy(&mutex) == 0);

    CHECK(pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK) == 0);
    CHECK(pthread_mutex_init(&mutex, &attr) == 0 && pthread_mutexattr_destroy(&attr) == 0);
    CHECK(pthread_mutex_lock(&mutex) == 0 && pthread_mutex_lock(&mutex) == EDEADLK);
    CHECK(pthread_mutex_unlock(&mutex) == 0 && pthread_mutex_unlock(&mutex) == EPERM);
    CHECK(pthread_mutex_destroy(&mutex) == 0);
}

void test_sync(void)
{
    test_join_cycle();
    test_handoff();
    test_spin();
    test_deadlines();
    test_competition();
    test_condition();
    test_mutex_types();
    puts("THREAD-TEST mutex rwlock barrier once condvar heap stdio PASS");
}
