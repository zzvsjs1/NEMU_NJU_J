#include "test.h"

#include <fcntl.h>
#include <reent.h>
#include <sched.h>
#include <sys/wait.h>
#include "nanos_thread_abi.h"
#include "pthread/internal.h"
#include "syscall.h"
#include "syscall_trap.h"

static _Thread_local bool fail_allocation;

void *__real_calloc(size_t count, size_t size);

void *__wrap_calloc(size_t count, size_t size)
{
    if (fail_allocation)
    {
        errno = ENOMEM;
        return NULL;
    }

    return __real_calloc(count, size);
}

static void *flush_all(void *unused)
{
    CHECK(fflush(NULL) == 0);
    return unused;
}

static void test_stream_lifetime(void)
{
    int channel[2];
    CHECK(pipe(channel) == 0);

    /* Failing to allocate an independent lock must leave the descriptor
     * open for a retry. A shared lock could deadlock the two pipe ends. */
    fail_allocation = true;
    FILE *stream = fdopen(channel[1], "w");
    fail_allocation = false;
    CHECK(!stream && errno == ENOMEM);
    stream = fdopen(channel[1], "w");
    CHECK(stream);
    flockfile(stream);
    flockfile(stream);

    /* The first member of Newlib's retargeted lock is the NavyLock. Wait
     * until the walker has pinned it and entered the contended path. */
    NavyLock *lock = (NavyLock *)stream->_lock;
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, flush_all, NULL) == 0);
    while (__atomic_load_n(&lock->state, __ATOMIC_ACQUIRE) != 2)
    {
        sched_yield();
    }

    CHECK(fclose(stream) == 0);
    CHECK(pthread_join(thread, NULL) == 0);
    CHECK(close(channel[0]) == 0);
}

static void *convert_decimal(void *argument)
{
    /* The exponent requires several cached powers of five in Newlib's
     * per-thread multiprecision state. */
    char *end;
    strtod("1.234567890123456789e-200", &end);
    CHECK(*end == '\0');
    CHECK(_REENT_MP_P5S(_REENT) && _REENT_MP_P5S(_REENT)->_next);
    return argument;
}

static void *cancel_open(void *argument)
{
    CHECK(pthread_cancel(pthread_self()) == 0);
    CHECK(fopen("/bin/no-such-thread-test-file", "r") == NULL);
    pthread_testcancel();
    return argument;
}

static void *cancel_format(void *argument)
{
    CHECK(pthread_cancel(pthread_self()) == 0);
    /* Exceed vdprintf's stack buffer so that it uses a temporary heap buffer. */
    CHECK(dprintf(-1, "%600s", "test") == -1);
    pthread_testcancel();
    return argument;
}

enum PublicOperation
{
    OPEN,
    READ,
    WRITE,
    CLOSE
};

static void *cancel_public_io(void *argument)
{
    char byte;
    CHECK(pthread_cancel(pthread_self()) == 0);
    switch ((enum PublicOperation)(uintptr_t)argument)
    {
    case OPEN:
        open("/bin/no-such-thread-test-file", O_RDONLY);
        break;
    case READ:
        read(-1, &byte, 1);
        break;
    case WRITE:
        write(-1, "x", 1);
        break;
    case CLOSE:
        close(-1);
        break;
    }

    /* Public entry points must consume the pending request themselves. */
    CHECK(0);
    return NULL;
}

static void check_inherited_lock(void *argument)
{
    /* The new worker must still see the main thread as the owner. */
    CHECK(ftrylockfile(argument) == EBUSY);
    pthread_exit(NULL);
}

static void test_first_worker(void)
{
    FILE *input = fopen("/bin/thread-test", "rb");
    CHECK(input);
    flockfile(input);
    flockfile(input);

    /* Exercise the lowest Navy creation entry point. A first worker that
     * bypasses pthread_create must still honour an existing stream lock. */
    NanosThreadCreate request = {
        .version = NANOS_THREAD_VERSION,
        .size = sizeof(request),
        .entry = (uintptr_t)check_inherited_lock,
        .argument = (uintptr_t)input,
    };
    intptr_t worker = nanos_trap(SYS_thread_create, (intptr_t)&request, sizeof(request), 0);
    CHECK(worker > 0);
    funlockfile(input);
    CHECK(pthread_join(worker, NULL) == 0);
    funlockfile(input);
    CHECK(fclose(input) == 0);
}

static void check_heap(void *(*worker)(void *), void *expected)
{
    void *baseline = NULL;
    for (unsigned i = 0; i < 40; ++i)
    {
        pthread_t thread;
        void *result;
        CHECK(pthread_create(&thread, NULL, worker, NULL) == 0);
        CHECK(pthread_join(thread, &result) == 0 && result == expected);

        /* Allow process-wide allocation during the warm-up iteration. Run
         * enough equal-size requests to exceed a page if they are leaked. */
        if (i == 0)
        {
            baseline = sbrk(0);
            CHECK(baseline != (void *)-1);
        }
        else
        {
            CHECK(sbrk(0) == baseline);
        }
    }
}

static void *read_forever(void *stream)
{
    CHECK(pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL) == 0);
    fgetc(stream);
    CHECK(0);
    return NULL;
}

static void *read_prompt(void *reader)
{
    CHECK(fgetc(reader) == 'Y');
    return NULL;
}

static void test_implicit_flush(void)
{
    int pipefd[2];
    CHECK(pipe(pipefd) == 0);
    FILE *busy = fdopen(pipefd[1], "w");
    char input[] = "Y", prompt[8], buffered[8];
    FILE *reader = fmemopen(input, 1, "r");
    FILE *line = fmemopen(prompt, sizeof(prompt), "w");
    FILE *full = fmemopen(buffered, sizeof(buffered), "w");
    CHECK(busy && reader && line && full);
    CHECK(setvbuf(reader, NULL, _IONBF, 0) == 0 && setvbuf(busy, NULL, _IOLBF, 128) == 0);
    CHECK(setvbuf(line, NULL, _IOLBF, 128) == 0 && setvbuf(full, NULL, _IOFBF, 128) == 0);
    CHECK(fputc('?', line) == '?' && !prompt[0] && fputc('X', full) == 'X' && !buffered[0]);

    /* A writer can be waiting for this reader to drain a pipe. The
     * implicit flush must skip busy outputs and still send the prompt. */
    flockfile(busy);
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, read_prompt, reader) == 0);
    CHECK(pthread_join(thread, NULL) == 0);
    funlockfile(busy);
    CHECK(prompt[0] == '?' && !buffered[0]);
    CHECK(fclose(reader) == 0 && fclose(line) == 0 && fclose(full) == 0);
    CHECK(fclose(busy) == 0 && close(pipefd[0]) == 0);
}

static void test_flush_error(void)
{
    int broken[2];
    int working[2];
    CHECK(pipe(broken) == 0 && pipe(working) == 0);
    FILE *first = fdopen(broken[1], "w");
    FILE *second = fdopen(working[1], "w");
    char contents[8];
    FILE *memory = fmemopen(contents, sizeof(contents), "w");
    char broken_buffer[128], working_buffer[128];
    CHECK(first && second && memory);
    CHECK(setvbuf(first, broken_buffer, _IOFBF, sizeof(broken_buffer)) == 0);
    CHECK(setvbuf(second, working_buffer, _IOFBF, sizeof(working_buffer)) == 0);
    CHECK(fputc('X', first) == 'X' && fputc('Y', second) == 'Y');
    CHECK(fputc('Z', memory) == 'Z' && contents[0] == '\0');
    CHECK(close(broken[0]) == 0);

    /* A directed flush must not touch the broken pipe. Queue a second
     * byte to check that the global walk still visits memory streams. */
    CHECK(fflush(memory) == 0 && contents[0] == 'Z' && !ferror(first));
    CHECK(fputc('!', memory) == '!' && contents[1] == '\0');

    /* The stream list is process-wide, but the error belongs to this
     * thread. A failed flush must not skip later output streams. */
    flockfile(second);
    errno = 0;
    CHECK(fflush(NULL) == EOF && errno == EPIPE);
    funlockfile(second);
    CHECK(ferror(first) && !ferror(second));
    CHECK(contents[0] == 'Z' && contents[1] == '!' && fclose(memory) == 0);
    char data;
    CHECK(fcntl(working[0], F_SETFL, O_NONBLOCK) == 0);
    CHECK(read(working[0], &data, 1) == 1 && data == 'Y');
    CHECK(fclose(first) == 0 && fclose(second) == 0 && close(working[0]) == 0);
}

static void test_exit_flush(void)
{
    /* The parent and child share one open file description. Buffered
     * read-ahead must not move the parent's cursor past unread bytes. */
    int fd = open("/bin/thread-test", O_RDONLY);
    int output[2];
    CHECK(fd >= 0 && pipe(output) == 0);
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0)
    {
        FILE *file = fdopen(fd, "r");
        static char read_buffer[128];
        CHECK(file && setvbuf(file, read_buffer, _IOFBF, sizeof(read_buffer)) == 0);
        CHECK(fgetc(file) == 0x7f && lseek(fd, 0, SEEK_CUR) > 1);
        CHECK(fflush(NULL) == 0 && lseek(fd, 0, SEEK_CUR) == 1);
        CHECK(fgetc(file) == 'E' && lseek(fd, 0, SEEK_CUR) > 2);

        int input[2];
        CHECK(close(output[0]) == 0 && pipe(input) == 0);
        FILE *reader = fdopen(input[0], "r");
        FILE *writer = fdopen(output[1], "w");
        static char buffer[128];
        CHECK(reader && writer && setvbuf(writer, buffer, _IOFBF, sizeof(buffer)) == 0);
        CHECK(fputc('X', writer) == 'X');

        /* The pipe stays open and empty. Exit must skip the busy input
         * stream while still flushing the independent output stream. */
        pthread_t thread;
        CHECK(pthread_create(&thread, NULL, read_forever, reader) == 0);
        while (ftrylockfile(reader) == 0)
        {
            funlockfile(reader);
            sched_yield();
        }

        exit(37);
    }

    int status;
    char data;
    CHECK(close(output[1]) == 0);
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 37);
    CHECK(lseek(fd, 0, SEEK_CUR) == 2 && close(fd) == 0);
    CHECK(read(output[0], &data, 1) == 1 && data == 'X');
    CHECK(close(output[0]) == 0);
}

void test_libc(void)
{
    test_first_worker();
    test_stream_lifetime();
    test_flush_error();
    test_implicit_flush();
    test_exit_flush();

    char path[8];
    CHECK(nanos_trap(SYS_link, 0, 0, 0) == -ENOSYS);
    CHECK(readlink("/bin/thread-test", path, sizeof(path)) == -1 && errno == ENOSYS);
    CHECK(symlink("/bin/thread-test", "/test-link") == -1 && errno == ENOSYS);

    check_heap(cancel_open, PTHREAD_CANCELED);
    check_heap(cancel_format, PTHREAD_CANCELED);
    check_heap(convert_decimal, NULL);

    for (unsigned operation = OPEN; operation <= CLOSE; ++operation)
    {
        pthread_t thread;
        void *result;
        CHECK(pthread_create(&thread, NULL, cancel_public_io, (void *)(uintptr_t)operation) == 0);
        CHECK(pthread_join(thread, &result) == 0 && result == PTHREAD_CANCELED);
    }
}
