#include "test.h"

#include <reent.h>
#include <signal.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/times.h>
#include "nanos_thread_abi.h"

static _Thread_local int initialised = 0x1234;
static _Thread_local _Alignas(64) unsigned char zeroed[7];
static unsigned constructor_calls;
static pthread_t main_thread;
static pthread_key_t key;
static unsigned destructor_calls;
static int pipefd[2];
static atomic_uint spinning;
static atomic_uint running;
static atomic_uint counter;

static clock_t monotonic_ticks(void)
{
    struct timespec ts;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    /* Match Newlib's units before applying the target's clock_t width. */
    uint64_t us = (uint64_t)ts.tv_sec * 1000000u + ts.tv_nsec / 1000u;
    return (clock_t)(us / (1000000u / CLOCKS_PER_SEC));
}

static void test_clocks(void)
{
    CHECK(sysconf(_SC_CLK_TCK) == CLOCKS_PER_SEC);
    CHECK(sysconf(_SC_NPROCESSORS_ONLN) == 1);
    CHECK(sysconf(_SC_THREAD_STACK_MIN) == PTHREAD_STACK_MIN);
    struct tms usage;
    clock_t before = monotonic_ticks();
    clock_t elapsed = times(&usage);
    clock_t after = monotonic_ticks();
    CHECK(before <= after ? before <= elapsed && elapsed <= after : elapsed >= before || elapsed <= after);
    CHECK(usage.tms_utime <= clock());
}

static void check_tls_image(void)
{
    /* Force a runtime observation. GCC may otherwise infer the alignment
     * directly from _Alignas without checking the loader's thread pointer. */
    volatile uintptr_t address = (uintptr_t)zeroed;
    CHECK(initialised == 0x1234 && zeroed[0] == 0 && (address & 63) == 0);
}

__attribute__((constructor)) static void check_constructor(void)
{
    check_tls_image();
    initialised = 1;
    ++constructor_calls;
}

static void destructor(void *arg)
{
    CHECK(arg == &initialised && initialised == 2);
    CHECK(pthread_getspecific(key) == NULL);
    if (++destructor_calls < 2)
    {
        CHECK(pthread_setspecific(key, arg) == 0);
    }
}

struct worker_info
{
    pid_t pid;
    pthread_t tid;
    uintptr_t frame;
    void *tls;
    int *error;
    struct _reent *reent;
};

static void *check_thread(void *arg)
{
    struct worker_info *info = arg;
    check_tls_image();
    CHECK(constructor_calls == 1 && !pthread_equal(main_thread, pthread_self()));
    CHECK(pthread_getspecific(key) == NULL && pthread_setspecific(key, &initialised) == 0);
    CHECK(write(pipefd[1], "w", 1) == 1);
    info->pid = getpid();
    info->tid = pthread_self();
    info->frame = (uintptr_t)&arg;
    info->tls = &initialised;
    info->error = &errno;
    info->reent = _REENT;
    initialised = 2;
    zeroed[0] = 3;
    errno = EBUSY;

    /* Neither party enters the kernel until the other has run. A cooperative
     * scheduler cannot get through this handshake on a single CPU. */
    atomic_store_explicit(&spinning, 1, memory_order_release);
    while (!atomic_load_explicit(&running, memory_order_acquire))
    {
    }

    for (unsigned i = 0; i < 30000; ++i)
    {
        atomic_fetch_add_explicit(&counter, 1, memory_order_relaxed);
    }

    CHECK(errno == EBUSY && initialised == 2 && zeroed[0] == 3);
    return arg;
}

static void test_identity(void)
{
    struct worker_info info;
    pthread_t worker;
    void *result = NULL;

    CHECK(pipe(pipefd) == 0);
    CHECK(pthread_kill(pthread_self(), SIGUSR1) == ENOTSUP);
    CHECK(pthread_sigmask(SIG_SETMASK, NULL, NULL) == ENOTSUP);
    CHECK(pthread_key_create(&key, destructor) == 0 && pthread_setspecific(key, &initialised) == 0);
    errno = EACCES;
    CHECK(pthread_create(&worker, NULL, check_thread, &info) == 0);
    while (!atomic_load_explicit(&spinning, memory_order_acquire))
    {
    }

    CHECK(info.tid == worker && info.pid == getpid());
    long page_size = sysconf(_SC_PAGESIZE);
    CHECK(page_size > 0 && info.frame / page_size != (uintptr_t)&info / page_size);
    CHECK(info.tls != &initialised && info.error != &errno && info.reent != _REENT);
    CHECK(*(int *)info.tls == 2 && *info.error == EBUSY);
    CHECK(pthread_getspecific(key) == &initialised);
    atomic_store_explicit(&running, 1, memory_order_release);
    for (unsigned i = 0; i < 30000; ++i)
    {
        atomic_fetch_add_explicit(&counter, 1, memory_order_relaxed);
    }

    CHECK(pthread_join(worker, &result) == 0);
    CHECK(result == &info && initialised == 1 && zeroed[0] == 0 && errno == EACCES);
    CHECK(counter == 60000 && destructor_calls == 2);
    CHECK(pthread_join(worker, NULL) == ESRCH && pthread_join(pthread_self(), NULL) == EDEADLK);
    CHECK(pthread_key_delete(key) == 0 && pthread_setspecific(key, NULL) == EINVAL);
    CHECK(pthread_key_create(&key, NULL) == 0 && pthread_getspecific(key) == NULL);
    CHECK(pthread_key_delete(key) == 0);

    char c;
    CHECK(read(pipefd[0], &c, 1) == 1 && c == 'w');

    /* A successful _r call preserves both error values. On failure only
     * the explicitly supplied record should receive the syscall error. */
    struct _reent other;
    _REENT_INIT_PTR(&other);
    CHECK(write(pipefd[1], "r", 1) == 1);
    _REENT_ERRNO(&other) = EBUSY;
    errno = EACCES;
    CHECK(_read_r(&other, pipefd[0], &c, 1) == 1 && c == 'r');
    CHECK(_REENT_ERRNO(&other) == EBUSY && errno == EACCES);
    CHECK(_read_r(&other, -1, &c, 1) == -1 && _REENT_ERRNO(&other) == EBADF);
    CHECK(errno == EACCES);
    CHECK(close(pipefd[0]) == 0 && close(pipefd[1]) == 0);
    puts("THREAD-TEST preemption TLS keys errno PASS");
}

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t completed = PTHREAD_COND_INITIALIZER;
static unsigned finished;
static _Alignas(16) char custom_stack[32768];

static void *return_tid(void *arg)
{
    if (arg == custom_stack)
    {
        CHECK((uintptr_t)&arg >= (uintptr_t)custom_stack && (uintptr_t)&arg < (uintptr_t)(custom_stack + sizeof(custom_stack)));
    }

    CHECK(pthread_mutex_lock(&gate) == 0);
    ++finished;
    CHECK(pthread_cond_signal(&completed) == 0);
    CHECK(pthread_mutex_unlock(&gate) == 0);
    pthread_exit((void *)(uintptr_t)pthread_self());
}

static void test_lifecycle(void)
{
    pthread_attr_t attr;
    pthread_t thread;
    void *result;
    size_t size;
    CHECK(pthread_attr_init(&attr) == 0);
    CHECK(pthread_attr_setstacksize(&attr, 1) == EINVAL);
    CHECK(pthread_attr_getguardsize(&attr, &size) == 0 && size > 0);
    CHECK(pthread_attr_setguardsize(&attr, 0) == 0 && pthread_attr_getguardsize(&attr, &size) == 0 && size == 0);
    CHECK(pthread_attr_setstack(&attr, custom_stack, sizeof(custom_stack)) == 0);
    CHECK(pthread_create(&thread, &attr, return_tid, custom_stack) == 0);
    CHECK(pthread_join(thread, &result) == 0 && (uintptr_t)result == thread);
    CHECK(pthread_attr_destroy(&attr) == 0);

    pthread_t stale = thread;
    void *heap = sbrk(0);
    CHECK(heap != (void *)-1);
    for (unsigned i = 0; i < 80; ++i)
    {
        CHECK(pthread_create(&thread, NULL, return_tid, NULL) == 0);
        CHECK(thread != stale && pthread_join(stale, NULL) == ESRCH);
        CHECK(pthread_join(thread, &result) == 0 && (uintptr_t)result == thread);
    }

    CHECK(sbrk(0) == heap);

    /* Hold the workers in one process until the kernel rejects a creation.
     * After joining them all, the next create must succeed again. */
    pthread_t workers[128];
    unsigned count = 0;
    CHECK(pthread_mutex_lock(&gate) == 0);
    while (count < sizeof(workers) / sizeof(workers[0]))
    {
        int rc = pthread_create(&workers[count], NULL, return_tid, NULL);
        if (rc != 0)
        {
            CHECK(rc == EAGAIN);
            break;
        }

        ++count;
    }

    CHECK(count >= 2 && count < sizeof(workers) / sizeof(workers[0]));
    CHECK(pthread_mutex_unlock(&gate) == 0);
    for (unsigned i = 0; i < count; ++i)
    {
        CHECK(pthread_join(workers[i], &result) == 0 && (uintptr_t)result == workers[i]);
    }

    CHECK(pthread_mutex_lock(&gate) == 0);
    unsigned target = finished + 2;
    CHECK(pthread_attr_init(&attr) == 0 && pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) == 0);
    CHECK(pthread_create(&thread, &attr, return_tid, NULL) == 0 && pthread_join(thread, NULL) == EINVAL);
    CHECK(pthread_attr_destroy(&attr) == 0);
    CHECK(pthread_create(&thread, NULL, return_tid, NULL) == 0 && pthread_detach(thread) == 0);
    CHECK(pthread_detach(thread) == EINVAL);
    while (finished < target)
    {
        CHECK(pthread_cond_wait(&completed, &gate) == 0);
    }

    CHECK(pthread_mutex_unlock(&gate) == 0);
    CHECK(pthread_mutex_destroy(&gate) == 0 && pthread_cond_destroy(&completed) == 0);
    puts("THREAD-TEST lifecycle detach exhaustion PASS");
}

static void *last_thread(void *arg)
{
    void *result = NULL;
    CHECK(pthread_join(main_thread, &result) == 0 && result == &main_thread);
    CHECK(initialised == 0x1234 && constructor_calls == 1);
    puts("THREAD-TEST main exited first PASS");
    return arg;
}

static void check_exit(void)
{
    puts("THREAD-TEST PASS");
}

int main(int argc, char **argv)
{
    main_thread = pthread_self();
    CHECK(main_thread == NANOS_INITIAL_TID && pthread_equal(main_thread, pthread_self()));
    if (argc == 2 && strcmp(argv[1], "--exec-child") == 0)
    {
        int old;
        CHECK(pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old) == 0 && old == PTHREAD_CANCEL_ENABLE);
        CHECK(initialised == 1 && constructor_calls == 1);
        return 31;
    }

    test_clocks();
    test_libc();
    test_identity();
    test_lifecycle();
    test_sync();
    test_cancellation();
    CHECK(argc && argv[0] && argv[0][0] == '/');
    test_fork(argv[0]);
    CHECK(atexit(check_exit) == 0);
    pthread_t final;
    CHECK(pthread_create(&final, NULL, last_thread, NULL) == 0);
    pthread_exit(&main_thread);
}
