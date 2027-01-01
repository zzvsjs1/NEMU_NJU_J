#define _GNU_SOURCE

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>
#include <sys/framebuffer.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "nanos_syscall_abi.h"
#include "nanos_thread_abi.h"
#include "syscall.h"
#include "syscall_trap.h"

// Small writes up to the current one-page pipe capacity are atomic.
enum
{
    PIPE_CAPACITY = 4096
};

typedef struct
{
    int fd;
    int started;
    size_t length;
    char *buffer;
    int error;
    int result;
    int *tls;
} Operation;

static char data[PIPE_CAPACITY];

static void *writer(void *argument)
{
    Operation *op = argument;
    __atomic_store_n(&op->started, 1, __ATOMIC_RELEASE);
    op->result = write(op->fd, op->buffer, op->length);
    op->error = errno;
    return NULL;
}

static void *reader(void *argument)
{
    static _Thread_local int reader_marker = 83;
    Operation *op = argument;
    op->tls = &reader_marker;
    __atomic_store_n(&op->started, 1, __ATOMIC_RELEASE);
    op->result = read(op->fd, op->buffer, op->length);
    op->error = errno;
    return NULL;
}

static void *poller(void *argument)
{
    Operation *op = argument;
    struct pollfd watch = {.fd = op->fd, .events = POLLIN};
    __atomic_store_n(&op->started, 1, __ATOMIC_RELEASE);
    op->result = poll(&watch, 1, -1);
    op->error = watch.revents;
    return NULL;
}

static pthread_t start_waiter(Operation *op, void *(*entry)(void *))
{
    pthread_t worker;
    assert(pthread_create(&worker, NULL, entry, op) == 0);
    while (!__atomic_load_n(&op->started, __ATOMIC_ACQUIRE))
    {
        assert(sched_yield() == 0);
    }

    // If preempted just after publishing started, the worker still needs
    // its next turn before the main thread can change the condition.
    assert(sched_yield() == 0);
    return worker;
}

static void check_writers(void)
{
    int fds[2];
    assert(pipe(fds) == 0);
    memset(data, 'x', sizeof(data));
    assert(write(fds[1], data, sizeof(data)) == sizeof(data));

    Operation small = {.fd = fds[1], .buffer = "a", .length = 1};
    Operation large = {.fd = fds[1], .buffer = "bbbb", .length = 4};
    pthread_t first = start_waiter(&small, writer);
    pthread_t second = start_waiter(&large, writer);

    // A single open description cannot store both pending lengths. Freeing
    // just one byte must suffice for the first writer to finish.
    assert(read(fds[0], data, 1) == 1);
    assert(pthread_join(first, NULL) == 0 && small.result == 1);
    assert(read(fds[0], data, sizeof(data)) == sizeof(data) && data[sizeof(data) - 1] == 'a');
    assert(pthread_join(second, NULL) == 0 && large.result == 4);
    assert(close(fds[1]) == 0);

    struct pollfd watch = {.fd = fds[0], .events = POLLIN};
    assert(poll(&watch, 1, 0) == 1 && watch.revents == (POLLIN | POLLHUP));
    assert(read(fds[0], data, sizeof(data)) == 4 && memcmp(data, "bbbb", 4) == 0);
    assert(read(fds[0], data, 1) == 0);
    assert(close(fds[0]) == 0);
}

static void check_reuse(void)
{
    int old[2], fresh[2];
    assert(pipe(old) == 0 && pipe(fresh) == 0);
    Operation input = {.fd = old[0], .buffer = data, .length = 1};
    Operation watch = {.fd = old[0]};
    pthread_t first = start_waiter(&input, reader);
    pthread_t second = start_waiter(&watch, poller);

    assert(dup2(fresh[0], old[0]) == old[0]);
    assert(write(fresh[1], "z", 1) == 1);
    assert(pthread_join(first, NULL) == 0 && input.result == -1 && input.error == EBADF);
    assert(pthread_join(second, NULL) == 0 && watch.result == 1 && watch.error == POLLNVAL);
    assert(read(old[0], data, 1) == 1 && data[0] == 'z');

    assert(close(fresh[0]) == 0 && close(fresh[1]) == 0);
    assert(close(old[0]) == 0 && close(old[1]) == 0);
}

static void check_bad_thread_request(void)
{
    NanosThreadCreate request = {.version = NANOS_THREAD_VERSION, .size = sizeof(request), .entry = (uintptr_t)reader};
    assert(nanos_trap(SYS_thread_create, (intptr_t)&request, sizeof(request) - 1, 0) == -EINVAL);
    assert(nanos_trap(SYS_thread_create, -8, sizeof(request), 0) == -EFAULT);
    request.reserved = 1;
    assert(nanos_trap(SYS_thread_create, (intptr_t)&request, sizeof(request), 0) == -EINVAL);
    request.reserved = 0;
    request.entry = 0;
    assert(nanos_trap(SYS_thread_create, (intptr_t)&request, sizeof(request), 0) == -EFAULT);
#if UINTPTR_MAX == UINT32_MAX
    request.entry = (UINT64_C(1) << 32) | (uintptr_t)reader;
    assert(nanos_trap(SYS_thread_create, (intptr_t)&request, sizeof(request), 0) == -EINVAL);
#endif

    request.entry = (uintptr_t)reader + 1;
    assert(nanos_trap(SYS_thread_create, (intptr_t)&request, sizeof(request), 0) == -EINVAL);
}

/** @brief Block on an unchanged word so only an explicit wake can complete this wait. */
static void *futex_waiter(void *argument)
{
    const NanosFutexWait request = {
        .version = NANOS_THREAD_VERSION,
        .size = sizeof(request),
        .address = (uintptr_t)argument,
        .expected = 1,
    };
    assert(nanos_trap(SYS_futex, (intptr_t)&request, sizeof(request), NANOS_FUTEX_WAIT) == 0);
    return NULL;
}

/** @brief Check raw WAIT and WAKE argument decoding, error returns and wake counts. */
static void check_futex(void)
{
    uint32_t word = 1;
    NanosFutexWait wait = {
        .version = NANOS_THREAD_VERSION,
        .size = sizeof(wait),
        .address = (uintptr_t)&word,
        .expected = 0,
    };

    // A mismatched word must never block, even without a deadline.
    assert(nanos_trap(SYS_futex, (intptr_t)&wait, sizeof(wait), NANOS_FUTEX_WAIT) == -EAGAIN);
    wait.expected = word;
    // An absolute timestamp near boot is already expired, even on a fast guest.
    wait.deadline_us = 1;
    assert(nanos_trap(SYS_futex, (intptr_t)&wait, sizeof(wait), NANOS_FUTEX_WAIT) == -ETIMEDOUT);
    assert(nanos_trap(SYS_futex, (intptr_t)&wait, sizeof(wait) - 1, NANOS_FUTEX_WAIT) == -EINVAL);
    assert(nanos_trap(SYS_futex, -8, sizeof(wait), NANOS_FUTEX_WAIT) == -EFAULT);
    assert(nanos_trap(SYS_futex, (intptr_t)&word, 1, -1) == -EINVAL);
    assert(nanos_trap(SYS_futex, (intptr_t)&word, -1, NANOS_FUTEX_WAKE) == -EINVAL);
    assert(nanos_trap(SYS_futex, (intptr_t)&word + 1, 1, NANOS_FUTEX_WAKE) == -EINVAL);
    assert(nanos_trap(SYS_futex, (intptr_t)&word, 1, NANOS_FUTEX_WAKE) == 0);
#if UINTPTR_MAX > UINT32_MAX
    // Narrowing this count before validation would turn it into a valid zero.
    assert(nanos_trap(SYS_futex, (intptr_t)&word, INT64_C(1) << 32, NANOS_FUTEX_WAKE) == -EINVAL);
#endif

    // A wake that reaches the kernel before the waiter queues returns zero.
    // Use the returned count to observe registration without a timing guess.
    pthread_t worker;
    assert(pthread_create(&worker, NULL, futex_waiter, &word) == 0);
    intptr_t woken;
    do
    {
        assert(sched_yield() == 0);
        woken = nanos_trap(SYS_futex, (intptr_t)&word, 1, NANOS_FUTEX_WAKE);
    } while (woken == 0);

    assert(woken == 1 && word == 1);
    assert(pthread_join(worker, NULL) == 0);
    printf("WAIT-TEST futex tid=%u\n", (unsigned)worker);
}

static void check_unmapped_buffer(void)
{
    int fds[2];
    assert(pipe(fds) == 0);
    char *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(page != MAP_FAILED);
    Operation input = {.fd = fds[0], .buffer = page, .length = 1};
    pthread_t worker = start_waiter(&input, reader);
    assert(munmap(page, 4096) == 0);
    assert(write(fds[1], "q", 1) == 1);
    assert(pthread_join(worker, NULL) == 0 && input.result == -1 && input.error == EFAULT);
    assert(read(fds[0], data, 1) == 1 && data[0] == 'q');
    assert(write(fds[1], page, 1) == -1 && errno == EFAULT);
    assert(close(fds[0]) == 0 && close(fds[1]) == 0);
}

static void check_output_bounds(void)
{
    // Make exactly four bytes accessible at the end of a mapping. Both
    // structures extend beyond that page. A failed copy must be atomic.
    char *page = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(page != MAP_FAILED && munmap(page + 4096, 4096) == 0);
    uint32_t *last = (uint32_t *)(page + 4096 - sizeof(uint32_t));
    *last = 44100;

    int fb = open("/dev/framebuffer", O_WRONLY);
    assert(fb >= 0);
    assert(ioctl(fb, FRAMEBUFFER_GET_INFO, (FramebufferInfo *)last) == -1 && errno == EFAULT);
    assert(*last == 44100 && close(fb) == 0);

    int audio = open("/dev/audio", O_RDWR);
    assert(audio >= 0);
    assert(ioctl(audio, AUDIO_SET_CONFIG, (AudioConfig *)last) == -1 && errno == EFAULT);
    assert(close(audio) == 0);

    // The elapsed word can have its sign bit set. Its value must remain
    // distinct from an error writing to the caller's accounting record.
    struct tms usage;
    assert(nanos_trap(SYS_times, (intptr_t)&usage, 0, 0) != 0 && usage.tms_stime == 0);
    usage.tms_stime = 1;
    uintptr_t elapsed;
    assert(nanos_trap(SYS_times, (intptr_t)&usage, (intptr_t)&elapsed, 0) == -EINVAL);
    assert(nanos_trap(SYS_times, (intptr_t)&usage, (intptr_t)&elapsed, 3) == -EINVAL);
    assert(nanos_trap(SYS_times, (intptr_t)&usage, (intptr_t)(page + 4096), 1) == -EFAULT && usage.tms_stime == 1);
    assert(gettimeofday((struct timeval *)(page + 4096), NULL) == -1 && errno == EFAULT);
    assert(times((struct tms *)(page + 4096)) == (clock_t)-1 && errno == EFAULT);

    // Seconds alone fit here. Check the fractional field before writing
    // anything, including the optional timezone returned by gettimeofday.
    uint64_t *tail = (uint64_t *)(page + 4096 - sizeof(uint64_t));
    *tail = 12345;
    struct timezone zone = {.tz_minuteswest = 17};
    assert(gettimeofday((struct timeval *)tail, &zone) == -1 && errno == EFAULT);
    assert(*tail == 12345 && zone.tz_minuteswest == 17);
    assert(clock_gettime(CLOCK_REALTIME, (struct timespec *)tail) == -1 && errno == EFAULT);
    assert(*tail == 12345);

    // RV32 pads the public structures to 16 bytes. The ABI
    // needs just 12, even when the padding would cross a page boundary.
    char *exact = page + 4096 - sizeof(int64_t) - sizeof(long);
    assert(nanos_trap(SYS_clock_gettime, CLOCK_REALTIME, (intptr_t)exact, NANOS_TIME64) == 0);
    assert(nanos_trap(SYS_gettimeofday, (intptr_t)exact, 0, NANOS_TIME64) == 0);
    assert(munmap(page, 4096) == 0);
}

static void check_public_clocks(void)
{
    _Static_assert(sizeof(time_t) == sizeof(int64_t), "pthread time_t must represent dates after January 2038");

    // Bracket the public calls with the kernel's full-width clock so the
    // same test works with both current and post-2038 emulator clocks.
    NanosClockPair before, after;
    assert(nanos_trap(SYS_clock_gettime, NANOS_CLOCK_PAIR, (intptr_t)&before, sizeof(before)) == 0);
    struct timeval wall;
    struct timezone zone = {.tz_minuteswest = 17, .tz_dsttime = 1};
    assert(gettimeofday(&wall, &zone) == 0);
    assert(zone.tz_minuteswest == 0 && zone.tz_dsttime == 0);
    assert(wall.tv_usec >= 0 && wall.tv_usec < 1000000);
    time_t stored;
    const time_t seconds = time(&stored);
    assert(stored == seconds && seconds >= wall.tv_sec);
    struct timespec real;
    assert(clock_gettime(CLOCK_REALTIME, &real) == 0);
    assert(real.tv_sec >= seconds && real.tv_nsec >= 0 && real.tv_nsec < 1000000000 && real.tv_nsec % 1000 == 0);
    assert(nanos_trap(SYS_clock_gettime, NANOS_CLOCK_PAIR, (intptr_t)&after, sizeof(after)) == 0);
    assert(wall.tv_sec >= 0 && (uint64_t)wall.tv_sec * 1000000 + wall.tv_usec >= before.realtime_us);
    assert((uint64_t)real.tv_sec * 1000000 + real.tv_nsec / 1000 <= after.realtime_us);
    assert(clock_gettime(NANOS_CLOCK_PAIR, &real) == -1 && errno == EINVAL);
    printf("WAIT-TEST clock seconds=%lld\n", (long long)seconds);
}

static void check_calendar(void)
{
    // Noon UTC on 1 January and 1 July 2040. Merely widening time_t
    // leaves ILP32 daylight-saving transition arithmetic vulnerable to
    // narrowing before the result is stored in Newlib's timezone table.
    const time_t winter = INT64_C(2209032000);
    const time_t summer = INT64_C(2224756800);
    assert(setenv("TZ", "EST5EDT,M3.2.0/2,M11.1.0/2", 1) == 0);
    tzset();

    struct tm local;
    assert(localtime_r(&winter, &local) == &local);
    assert(local.tm_year == 140 && local.tm_mon == 0 && local.tm_mday == 1 && local.tm_hour == 7 && local.tm_isdst == 0);
    assert(mktime(&local) == winter);
    assert(localtime_r(&summer, &local) == &local);
    assert(local.tm_year == 140 && local.tm_mon == 6 && local.tm_mday == 1 && local.tm_hour == 8 && local.tm_isdst == 1);
    assert(mktime(&local) == summer);

    assert(unsetenv("TZ") == 0);
    tzset();
    assert(localtime_r(&summer, &local) == &local);
    assert(local.tm_hour == 12 && local.tm_isdst == 0);
    assert(mktime(&local) == summer);
}

static void check_unaligned_outputs(void)
{
    // Raw traps can pass any mapped byte address. Keep every typed access
    // in this test aligned too, even on machines that tolerate odd stores.
    char *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(page != MAP_FAILED);
    char *out = page + 1;
    char *extra = page + 513;
    memset(page, 0xff, 4096);

    // The original raw traps still use two native longs, even when the
    // calling application has been rebuilt with a wider time_t.
    struct
    {
        long tv_sec;
        long tv_nsec;
    } now;

    assert(nanos_trap(SYS_clock_gettime, CLOCK_MONOTONIC, (intptr_t)out, 0) == 0);
    memcpy(&now, out, sizeof(now));
    assert(now.tv_sec >= 0 && now.tv_nsec >= 0 && now.tv_nsec < 1000000000);
    assert((unsigned char)out[sizeof(now)] == 0xff);

    assert(nanos_trap(SYS_clock_gettime, CLOCK_MONOTONIC, (intptr_t)out, -1) == -EINVAL);
    assert(nanos_trap(SYS_gettimeofday, (intptr_t)out, (intptr_t)extra, -1) == -EINVAL);
    NanosClockPair pair_sample;
    assert(nanos_trap(SYS_clock_gettime, NANOS_CLOCK_PAIR, (intptr_t)out, 0) == -EINVAL);
    assert(memcmp(out, &now, sizeof(now)) == 0);
    assert(nanos_trap(SYS_clock_gettime, NANOS_CLOCK_PAIR, (intptr_t)out, sizeof(pair_sample)) == 0);
    memcpy(&pair_sample, out, sizeof(pair_sample));
    assert(pair_sample.monotonic_us >= (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000 && pair_sample.realtime_us > 0);

    long seconds;
    out[sizeof(seconds)] = 42;
    intptr_t result = nanos_trap(SYS_time, (intptr_t)out, 0, 0);
    memcpy(&seconds, out, sizeof(seconds));
    assert(seconds == result && out[sizeof(seconds)] == 42);

    struct
    {
        long tv_sec;
        long tv_usec;
    } wall;

    out[sizeof(wall)] = 42;
    int zone[2];
    assert(nanos_trap(SYS_gettimeofday, (intptr_t)out, (intptr_t)extra, 0) == 0);
    memcpy(&wall, out, sizeof(wall));
    memcpy(zone, extra, sizeof(zone));
    assert((unsigned long)wall.tv_sec >= (unsigned long)seconds && wall.tv_usec >= 0 && wall.tv_usec < 1000000);
    assert(out[sizeof(wall)] == 42);
    assert(zone[0] == 0 && zone[1] == 0);

    // Wide traps write only the defined fields, leaving any tail padding intact.
    const size_t wide_bytes = sizeof(int64_t) + sizeof(long);
    out[wide_bytes] = 42;
    struct timeval wide_wall;
    assert(nanos_trap(SYS_gettimeofday, (intptr_t)out, 0, NANOS_TIME64) == 0);
    memcpy(&wide_wall, out, sizeof(wide_wall));
    assert(wide_wall.tv_sec >= (int64_t)(pair_sample.realtime_us / 1000000) && wide_wall.tv_usec >= 0 && wide_wall.tv_usec < 1000000);
    assert(out[wide_bytes] == 42);
    struct timespec wide_now;
    assert(nanos_trap(SYS_clock_gettime, CLOCK_REALTIME, (intptr_t)out, NANOS_TIME64) == 0);
    memcpy(&wide_now, out, sizeof(wide_now));
    assert(wide_now.tv_sec >= wide_wall.tv_sec && wide_now.tv_nsec >= 0 && wide_now.tv_nsec < 1000000000);
    assert(out[wide_bytes] == 42);

    int directory = open("/bin", O_RDONLY | O_DIRECTORY);
    assert(directory >= 0);
    NanosStat path, fd;
    assert(nanos_trap(SYS_stat, (intptr_t) "/bin", (intptr_t)out, 0) == 0);
    assert(nanos_trap(SYS_fstat, directory, (intptr_t)extra, 0) == 0);
    memcpy(&path, out, sizeof(path));
    memcpy(&fd, extra, sizeof(fd));
    assert((path.mode & NANOS_S_IFMT) == NANOS_S_IFDIR && path.mode == fd.mode && path.ino == fd.ino);
    NanosDirent entry;
    assert(nanos_trap(SYS_getdents, directory, (intptr_t)out, sizeof(entry)) == (intptr_t)sizeof(entry));
    memcpy(&entry, out, sizeof(entry));
    assert(entry.name[0] && entry.off > 0 && close(directory) == 0);

    int pair[2];
    assert(nanos_trap(SYS_pipe2, (intptr_t)out, 0, 0) == 0);
    memcpy(pair, out, sizeof(pair));
    assert(close(pair[0]) == 0 && close(pair[1]) == 0);
    assert((unsigned char)page[0] == 0xff && munmap(page, 4096) == 0);
}

static void *return_argument(void *argument)
{
    return argument;
}

static void *create_below_guard(void *argument)
{
    pthread_t child;
    void *result;
    assert(pthread_create(&child, NULL, return_argument, argument) == 0);
    assert(pthread_join(child, &result) == 0 && result == argument);
    printf("WAIT-TEST reclaim tid=%u\n", (unsigned)child);
    return NULL;
}

static void check_page_reclamation(void)
{
    // An unmapped guard costs no physical memory and forces the next
    // stack into a different page table. Check both allocation levels
    // against the kernel's page counts in the serial log.
    pthread_attr_t attr;
    assert(pthread_attr_init(&attr) == 0);
    for (size_t i = 1; i <= 3; i++)
    {
        pthread_t parent;
        assert(pthread_attr_setguardsize(&attr, i * 4 * 1024 * 1024) == 0);
        assert(pthread_create(&parent, &attr, create_below_guard, &attr) == 0);
        assert(pthread_join(parent, NULL) == 0);
        printf("WAIT-TEST reclaim tid=%u\n", (unsigned)parent);
    }

    assert(pthread_attr_destroy(&attr) == 0);
}

static void check_directory(void)
{
    DIR *directory = opendir("/bin");
    assert(directory);

    struct stat path, descriptor;
    assert(stat("/bin", &path) == 0 && fstat(dirfd(directory), &descriptor) == 0);
    assert(S_ISDIR(path.st_mode) && path.st_mode == descriptor.st_mode && path.st_ino == descriptor.st_ino);
    assert(stat("/bin/no-such-entry", &path) == -1 && errno == ENOENT);
    assert(fstat(-1, &descriptor) == -1 && errno == EBADF);

    // A rewind must reset both the kernel iterator and the saved cookie.
    const struct dirent *entry = readdir(directory);
    assert(entry && entry->d_off > 0);
    struct dirent first = *entry;

    rewinddir(directory);
    assert(telldir(directory) == 0);
    entry = readdir(directory);
    assert(entry && entry->d_off == first.d_off && !strcmp(entry->d_name, first.d_name));
    assert(closedir(directory) == 0);
}

static void check_file_offsets(void)
{
    // A second descriptor must see both the bytes written to the test disk
    // and the first descriptor's updated file position. Never truncate an
    // existing file if the test is run outside its private image.
    const char *path = "/wait-test.tmp";
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    assert(fd >= 0);
    int other = dup(fd);
    assert(other >= 0 && write(fd, "test", 4) == 4);
    assert(lseek(other, 0, SEEK_CUR) == 4 && lseek(other, 0, SEEK_SET) == 0);
    assert(read(fd, data, 4) == 4 && memcmp(data, "test", 4) == 0);
    assert(close(fd) == 0 && close(other) == 0);
    assert(unlink(path) == 0);
}

static void check_idle(void)
{
    struct timespec start, end;
    struct pollfd disabled = {.fd = -1, .events = POLLIN, .revents = POLLERR};
    assert(clock_gettime(CLOCK_MONOTONIC, &start) == 0);
    assert(poll(&disabled, 1, 10) == 0 && disabled.revents == 0);
    assert(nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL) == 0);
    assert(clock_gettime(CLOCK_MONOTONIC, &end) == 0);
    assert((int64_t)(end.tv_sec - start.tv_sec) * 1000000000 + end.tv_nsec - start.tv_nsec >= 20000000);
    assert(nanosleep(&(struct timespec){.tv_nsec = 1000000000}, NULL) == -1 && errno == EINVAL);
    assert(nanosleep(&(struct timespec){.tv_sec = INT64_MAX}, NULL) == -1 && errno == EOVERFLOW);
}

static _Thread_local int image_tls = 73;

static void check_failed_exec(char *path)
{
    char *arguments[70];
    for (size_t i = 0; i < 69; i++)
    {
        arguments[i] = path;
    }

    arguments[69] = NULL;
    assert(execve(path, arguments, NULL) == -1 && errno == E2BIG);

    static char large[32769];
    memset(large, 'x', sizeof(large) - 1);
    arguments[1] = large;
    arguments[2] = NULL;
    assert(execve(path, arguments, NULL) == -1 && errno == E2BIG);

    // A single argument plus argc, argv[0] and two terminators would
    // consume all eight pages. Reject it before replacing this image.
    large[32768 - 4 * sizeof(uintptr_t) - 1] = '\0';
    char *exact[] = {large, NULL};
    image_tls = 91;
    assert(execve(path, exact, NULL) == -1 && errno == E2BIG);
    assert(image_tls == 91 && exact[0] == large && large[0] == 'x');
    image_tls = 73;

    // Even one byte beyond the budget costs a whole word on the stack.
    large[32768 - NANOS_THREAD_STACK_MIN - 4 * sizeof(uintptr_t)] = '\0';
    assert(execve(path, exact, NULL) == -1 && errno == E2BIG);

    // A terminator on an inaccessible page must fail before loading or
    // replacing the original stack. Subsequent syscalls still use this TLS.
    char *page = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(page != MAP_FAILED);
    assert(munmap(page + 4096, 4096) == 0);
    page[4095] = 'x';
    arguments[1] = page + 4095;
    assert(execve(path, arguments, NULL) == -1 && errno == EFAULT);
    assert(execve(page + 4096, NULL, NULL) == -1 && errno == EFAULT);
    assert(open(page + 4095, O_RDONLY) == -1 && errno == EFAULT);

    // Short fixed-size results need the same full-range check as I/O.
    // A failed pipe allocation must not consume either descriptor slot.
    int *pair = (int *)(page + 4096 - sizeof(int));
    *pair = -1;
    for (int i = 0; i < 70; ++i)
    {
        assert(pipe(pair) == -1 && errno == EFAULT && *pair == -1);
    }

    assert(clock_gettime(CLOCK_MONOTONIC, (struct timespec *)(page + 4096)) == -1 && errno == EFAULT);
    assert(nanos_trap(SYS_clock_gettime, NANOS_CLOCK_PAIR, (intptr_t)(page + 4096 - sizeof(uint64_t)), sizeof(NanosClockPair)) == -EFAULT);
    assert(munmap(page, 4096) == 0);
}

static void check_exec_with_reader(char *program)
{
    pid_t child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        int fds[2];
        assert(pipe2(fds, O_CLOEXEC) == 0);
        assert(dup2(fds[0], 47) == 47);
        assert(fcntl(47, F_SETFD, FD_CLOEXEC) == 0);
        Operation op = {.fd = fds[0], .buffer = data, .length = 1};
        start_waiter(&op, reader);
        image_tls = 42;

        // Fork must preserve addresses pointing into a sibling's storage.
        // Only the parent still has a live thread owning that reservation.
        void *page = (void *)((uintptr_t)op.tls & ~(uintptr_t)4095);
        assert(munmap(page, 4096) == -1 && errno == EINVAL);
        pid_t nested = fork();
        assert(nested >= 0);
        if (nested == 0)
        {
            _exit(*op.tls == 83 && munmap(page, 4096) == 0 ? 0 : 1);
        }

        int nested_status;
        assert(waitpid(nested, &nested_status, 0) == nested && WIFEXITED(nested_status) && WEXITSTATUS(nested_status) == 0);
        assert(*op.tls == 83);

        // A failed exec preserves both threads. A successful exec must
        // withdraw the blocked sibling and replace this thread's TLS.
        char *arguments[] = {program, "--after-exec", NULL};
        assert(execve("/bin/no-such-program", arguments, NULL) == -1);
        assert(image_tls == 42 && fcntl(47, F_GETFD) == FD_CLOEXEC);
        execve(program, arguments, NULL);
        _exit(1);
    }

    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 43);
}

static void check_process_reuse(void)
{
    int capacity = -1;
    for (int pass = 0; pass < 2; ++pass)
    {
        int live = 0;
        for (;;)
        {
            pid_t child = fork();
            if (child < 0)
            {
                assert(errno == EAGAIN);
                break;
            }

            if (child == 0)
            {
                _exit(17);
            }

            ++live;
        }

        // Each PID stays reserved until waitpid. After reaping all of
        // them, a second pass must see the same number of usable slots.
        assert(live > 0 && (capacity == -1 || capacity == live));
        capacity = live;
        for (int i = 0; i < live; ++i)
        {
            int status;
            assert(waitpid(-1, &status, 0) > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 17);
        }

        assert(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
    }

    printf("WAIT-TEST process capacity=%d twice\n", capacity);
}

int main(int argc, char **argv)
{
    assert(argc && argv[0]);
    if (argc == 2 && strcmp(argv[1], "--after-exec") == 0)
    {
        assert(image_tls == 73 && fcntl(47, F_GETFD) == -1 && errno == EBADF);
        return 43;
    }

    check_bad_thread_request();
    check_futex();
    check_public_clocks();
    check_calendar();
    check_unaligned_outputs();
    check_failed_exec(argv[0]);
    check_writers();
    check_reuse();
    check_unmapped_buffer();
    check_output_bounds();
    check_directory();
    check_file_offsets();
    check_page_reclamation();
    check_idle();
    check_exec_with_reader(argv[0]);
    check_process_reuse();
    puts("WAIT-TEST PASS");
    return 0;
}
