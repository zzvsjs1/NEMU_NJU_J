#include <assert.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

_Static_assert(SINGLE_TEST_SCALE > 0 && SINGLE_TEST_SCALE <= INT_MAX / 1000, "single-test loop count must fit a positive int");

/* The older Newlib headers hide the declaration for some targets. */
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC ((clockid_t)4)
extern int clock_gettime(clockid_t clock_id, struct timespec *tp);
#endif

static uint64_t now_us(void)
{
    struct timespec now;
    assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    return (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

int main(void)
{
    /* No pthread calls, SDL workers or helpers. Keep the same executable
     * usable as a control on a kernel which predates thread support. */
    const int pid = getpid();
    assert(pid > 0);
    const int fd = open("/bin/single-test", O_RDONLY);
    assert(fd >= 0);

    /* Read the seed once per round to keep repeated work observable. */
    volatile uint32_t seed = 1;
    const uint64_t start = now_us();
    for (int round = 0; round < SINGLE_TEST_SCALE; ++round)
    {
        uint32_t value = seed;
        for (int i = 0; i < 2500000; ++i)
        {
            value ^= value << 13;
            value ^= value >> 17;
            value ^= value << 5;
        }

        assert(value == UINT32_C(0x4bd68122));
    }

    const uint64_t compute = now_us();
    for (int i = 0; i < 1000 * SINGLE_TEST_SCALE; ++i)
    {
        assert(getpid() == pid);
    }

    const uint64_t traps = now_us();
    for (int i = 0; i < 1000 * SINGLE_TEST_SCALE; ++i)
    {
        const size_t size = 64 + (i & 255);
        uint8_t *p = malloc(size);
        assert(p);
        p[size - 1] = (uint8_t)i;
        p = realloc(p, size + 32);
        assert(p && p[size - 1] == (uint8_t)i);
        free(p);
    }

    const uint64_t heap = now_us();
    for (int i = 0; i < 200 * SINGLE_TEST_SCALE; ++i)
    {
        char header[32];
        assert(lseek(fd, 0, SEEK_SET) == 0);
        assert(read(fd, header, sizeof(header)) == sizeof(header));
        assert(memcmp(header, "\177ELF", 4) == 0);
    }

    const uint64_t files = now_us();
    assert(close(fd) == 0);
    assert(start <= compute && compute <= traps && traps <= heap && heap <= files);
    /* The original 32-bit Newlib lacks long long formatting. */
    assert(files - start <= ULONG_MAX);
    printf("SINGLE-TEST PASS scale=%d compute_us=%lu getpid_us=%lu heap_us=%lu file_us=%lu\n", SINGLE_TEST_SCALE, (unsigned long)(compute - start),
           (unsigned long)(traps - compute), (unsigned long)(heap - traps), (unsigned long)(files - heap));
    return 0;
}
