#include <errno.h>
#include <navy/app.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
#include "nanos_syscall_abi.h"
#include "syscall.h"
#include "syscall_trap.h"

static int checked_result(intptr_t result)
{
    if (result < 0)
    {
        errno = (int)-result;
        return -1;
    }

    return (int)result;
}

int poll(struct pollfd *fds, nfds_t count, int timeout_ms)
{
    return checked_result(nanos_cancellable_trap(SYS_poll, (intptr_t)fds, count, timeout_ms));
}

int nanosleep(const struct timespec *request, struct timespec *remaining)
{
    if (request == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    if (request->tv_sec < 0 || request->tv_nsec < 0 || request->tv_nsec >= 1000000000L)
    {
        errno = EINVAL;
        return -1;
    }

    /* Never pass the C library's time_t layout across architectures. A
     * completed sleep leaves remaining untouched. There are no signals yet. */
    (void)remaining;
    NanosTimespec duration = {.sec = request->tv_sec, .nsec = request->tv_nsec};
    return checked_result(nanos_cancellable_trap(SYS_nanosleep, (intptr_t)&duration, sizeof(duration), 0));
}

int usleep(useconds_t us)
{
    struct timespec duration = {.tv_sec = us / 1000000, .tv_nsec = (long)(us % 1000000) * 1000};
    return nanosleep(&duration, NULL);
}

unsigned sleep(unsigned seconds)
{
    struct timespec duration = {.tv_sec = seconds};
    return nanosleep(&duration, NULL) == 0 ? 0 : seconds;
}

pid_t navy_spawn_group(void)
{
    return checked_result(nanos_trap(SYS_spawn_group, 0, 0, 0));
}

int navy_focus_group(pid_t pid)
{
    return checked_result(nanos_trap(SYS_focus_group, pid, 0, 0));
}

int navy_group_alive(pid_t launch_pid)
{
    return checked_result(nanos_trap(SYS_group_alive, launch_pid, 0, 0));
}
