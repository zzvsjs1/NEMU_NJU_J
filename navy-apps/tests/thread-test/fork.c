#include "test.h"

#include <sys/wait.h>
#include "nanos_thread_abi.h"
#include "syscall_trap.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int order;
static pthread_t original;
static _Thread_local int caller_data;

static void prepare_first(void)
{
    CHECK(pthread_mutex_lock(&lock) == 0);
    order = order * 10 + 1;
}

static void prepare_second(void)
{
    order = order * 10 + 2;
}

static void resume_first(void)
{
    order = order * 10 + 3;
    CHECK(pthread_mutex_unlock(&lock) == 0);
}

static void parent_second(void)
{
    order = order * 10 + 4;
}

static void child_second(void)
{
    order = order * 10 + 5;
}

static void *fork_worker(void *arg)
{
    caller_data = 7;
    int old;
    CHECK(pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old) == 0 && old == PTHREAD_CANCEL_ENABLE);
    pid_t child = fork();
    CHECK(child >= 0 && caller_data == 7);
    if (child == 0)
    {
        CHECK(pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old) == 0 && old == PTHREAD_CANCEL_DISABLE);
        CHECK(nanos_trap(SYS_thread_cancel_state, NANOS_CANCEL_DISABLE, 0, 0) == NANOS_CANCEL_ENABLE);
        CHECK(order == 2135 && pthread_join(original, NULL) == ESRCH);
        char *argv[] = {arg, "--exec-child", NULL};
        char *envp[] = {NULL};
        CHECK(execve("/bin/no-such-executable", argv, envp) == -1);
        CHECK(pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old) == 0 && old == PTHREAD_CANCEL_DISABLE);
        CHECK(caller_data == 7 && pthread_mutex_trylock(&lock) == 0 && pthread_mutex_unlock(&lock) == 0);
        execve(argv[0], argv, envp);
        CHECK(0);
    }

    CHECK(order == 2134);
    int status;
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 31);
    CHECK(pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old) == 0 && old == PTHREAD_CANCEL_DISABLE);
    return NULL;
}

void test_fork(const char *program)
{
    original = pthread_self();
    CHECK(pthread_atfork(prepare_first, resume_first, resume_first) == 0);
    CHECK(pthread_atfork(prepare_second, parent_second, child_second) == 0);
    pthread_t worker;
    CHECK(pthread_create(&worker, NULL, fork_worker, (void *)program) == 0);
    CHECK(pthread_join(worker, NULL) == 0 && caller_data == 0);
    CHECK(pthread_mutex_destroy(&lock) == 0);
    puts("THREAD-TEST fork atfork exec PASS");
}
