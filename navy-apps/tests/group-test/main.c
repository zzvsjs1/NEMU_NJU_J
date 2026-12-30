#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

/* This binary is installed in the five ordinary games slots of a private
 * image. Each application has one thread except for PID 2, which has eight.
 * Neither workers nor main loops yield or block during the sampling period. */
enum
{
    WORKERS = 7
};

static unsigned stop;
static uint64_t results[WORKERS];

static uint64_t now_us(void)
{
    struct timespec time;
    assert(clock_gettime(CLOCK_MONOTONIC, &time) == 0);
    return (uint64_t)time.tv_sec * 1000000 + time.tv_nsec / 1000;
}

static uint32_t compute(uint32_t value)
{
    /* A bounded, deterministic chunk keeps the clock reads from dominating
     * interpreter measurements. The published result keeps the work live. */
    for (unsigned i = 0; i < 4096; ++i)
    {
        value ^= value << 13;
        value ^= value >> 17;
        value ^= value << 5;
    }

    return value;
}

static void *worker(void *argument)
{
    uint32_t state = 1;
    uint64_t chunks = 0;
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE))
    {
        state = compute(state);
        ++chunks;
    }

    assert(state != 0 && state != 1);
    *(uint64_t *)argument = chunks;
    return NULL;
}

int main(void)
{
    const int pid = getpid();
    assert(pid >= 1 && pid <= 5);
    const unsigned count = pid == 2 ? WORKERS : 0;
    pthread_t handles[WORKERS];

    for (unsigned i = 0; i < count; ++i)
    {
        assert(pthread_create(&handles[i], NULL, worker, &results[i]) == 0);
    }

    uint32_t state = 1;
    uint64_t chunks = 0;
    uint64_t last = now_us();
    const uint64_t until = last + (uint64_t)GROUP_TEST_MS * 1000;
    uint64_t max_gap = 0;

    do
    {
        state = compute(state);
        ++chunks;
        uint64_t now = now_us();
        if (now - last > max_gap)
        {
            max_gap = now - last;
        }

        last = now;
    } while (last < until);

    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);

    /* Count useful work separately from kernel instructions. Summing after
     * join keeps shared counter traffic out of the timed compute loops. */
    for (unsigned i = 0; i < count; ++i)
    {
        assert(pthread_join(handles[i], NULL) == 0 && results[i] > 0);
        chunks += results[i];
    }

    assert(state != 0 && state != 1);
    printf("GROUP-TEST PASS pid=%d threads=%u max_gap_us=%lu chunks=%llu\n", pid, count + 1, (unsigned long)max_gap, (unsigned long long)chunks);
    return 0;
}
