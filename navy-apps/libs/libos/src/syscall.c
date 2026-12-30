#include <unistd.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <arpa/inet.h>
#include <sys/audio.h>
#include <sys/framebuffer.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/synth.h>
#include <sys/wait.h>
#include <sys/yield.h>
#include "syscall.h"
#include "syscall_trap.h"
#include "nanos_abi.h"

#include <malloc.h>
#include "pthread/internal.h"

#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME ((clockid_t)1)
#endif

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC ((clockid_t)4)
#endif

intptr_t _syscall_(intptr_t type, intptr_t a0, intptr_t a1, intptr_t a2)
{
    return nanos_trap(type, a0, a1, a2);
}

/*
 * Convert the kernel's small negative-error convention into libc's -1/errno
 * convention.  Nanos-lite usually returns plain -1, so fallback_errno supplies
 * the best local errno for that call.
 */
static int syscall_ret_errno(int ret, int fallback_errno)
{
    if (ret < 0)
    {
        errno = ret == -1 ? fallback_errno : -ret;
        return -1;
    }

    return ret;
}

/*
 * New process/IPC calls return precise negative Navy errno values.  Keep the
 * conversion pointer-sized: an RV64 mapping must not be truncated to an int.
 */
static intptr_t syscall_result(intptr_t ret)
{
    if (ret < 0 && ret >= -4095)
    {
        errno = (int)-ret;
        return -1;
    }

    return ret;
}

int sched_yield(void)
{
    return syscall_result(_syscall_(SYS_yield, 0, 0, 0));
}

void _exit(int status)
{
    _syscall_(SYS_exit, status, 0, 0);
    while (1)
        ;
}

/* Deliver cancellation at the public POSIX boundary. Newlib calls the _r
 * variants while it owns temporary buffers or reserved FILE slots. Those
 * paths use the raw entries below so a syscall error returns to their
 * cleanup code before the next cancellation point can exit this thread. */
int open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT)
    {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }

    /* Nonblocking open and close are also used for Newlib's internal
     * cleanup. Only their public POSIX wrappers consume cancellation. */
    pthread_testcancel();
    return syscall_result(nanos_trap(SYS_open, (intptr_t)path, flags, mode));
}

_READ_WRITE_RETURN_TYPE read(int fd, void *buf, size_t count)
{
    return syscall_result(nanos_cancellable_trap(SYS_read, fd, (intptr_t)buf, count));
}

_READ_WRITE_RETURN_TYPE write(int fd, const void *buf, size_t count)
{
    return syscall_result(nanos_cancellable_trap(SYS_write, fd, (intptr_t)buf, count));
}

int close(int fd)
{
    pthread_testcancel();
    return syscall_result(nanos_trap(SYS_close, fd, 0, 0));
}

int _open(const char *path, int flags, mode_t mode)
{
    return syscall_result(_syscall_(SYS_open, (intptr_t)path, flags, mode));
}

_READ_WRITE_RETURN_TYPE _write(int fd, const void *buf, size_t count)
{
    return syscall_result(_syscall_(SYS_write, fd, (intptr_t)buf, count));
}

static void *adjust_break(ptrdiff_t increment)
{
    extern char _end;
    static uintptr_t program_break;
    const uintptr_t minimum_break = (uintptr_t)&_end;

    if (program_break == 0)
    {
        program_break = minimum_break;
    }

    const uintptr_t old_break = program_break;
    uintptr_t new_break;

    /*
     * Heap addresses are integers here: pointer arithmetic outside the original
     * image object is undefined, and a wrapped allocation must not look like a
     * successful request below the kernel's current break. Compute the negative
     * magnitude without negating PTRDIFF_MIN.
     */
    if (increment < 0)
    {
        const uintptr_t magnitude = (uintptr_t)(-(increment + 1)) + 1u;

        if (magnitude > old_break - minimum_break)
        {
            errno = ENOMEM;
            return (void *)-1;
        }

        new_break = old_break - magnitude;
    }
    else
    {
        if ((uintptr_t)increment > UINTPTR_MAX - old_break)
        {
            errno = ENOMEM;
            return (void *)-1;
        }

        new_break = old_break + (uintptr_t)increment;
    }

    if (_syscall_(SYS_brk, (intptr_t)new_break, 0, 0) != 0)
    {
        errno = ENOMEM;
        return (void *)-1;
    }

    program_break = new_break;
    return (void *)old_break;
}

void *_sbrk(ptrdiff_t increment)
{
    /* Direct sbrk callers must serialise with the allocator. Newlib's heap
     * lock is recursive because malloc also calls through this entry point. */
    __malloc_lock(_REENT);
    void *result = adjust_break(increment);
    __malloc_unlock(_REENT);
    return result;
}

_READ_WRITE_RETURN_TYPE _read(int fd, void *buf, size_t count)
{
    return syscall_result(_syscall_(SYS_read, fd, (intptr_t)buf, count));
}

int _close(int fd)
{
    return syscall_result(_syscall_(SYS_close, fd, 0, 0));
}

/*
 * connect() passes the caller's address straight to Nanos-lite. Check each
 * field used by the kernel so an ABI mismatch fails at compile time, before
 * the kernel could interpret the port or address at the wrong offset.
 */
_Static_assert(AF_INET == NANOS_AF_INET && SOCK_STREAM == NANOS_SOCK_STREAM && SOCK_DGRAM == NANOS_SOCK_DGRAM, "socket ABI");
_Static_assert(IPPROTO_TCP == NANOS_IPPROTO_TCP && IPPROTO_UDP == NANOS_IPPROTO_UDP, "IPv4 protocol ABI");
_Static_assert(sizeof(struct sockaddr_in) == sizeof(NanosSockAddr4), "IPv4 socket address size");
_Static_assert(offsetof(struct sockaddr_in, sin_family) == offsetof(NanosSockAddr4, family), "IPv4 family offset");
_Static_assert(offsetof(struct sockaddr_in, sin_port) == offsetof(NanosSockAddr4, port), "IPv4 port offset");
_Static_assert(offsetof(struct sockaddr_in, sin_addr) == offsetof(NanosSockAddr4, address), "IPv4 address offset");
_Static_assert(sizeof(struct in_addr) == sizeof(uint32_t), "IPv4 address size");

int socket(int domain, int type, int protocol)
{
    return syscall_result(_syscall_(SYS_socket, domain, type, protocol));
}

int connect(int fd, const struct sockaddr *address, socklen_t length)
{
    return syscall_result(nanos_cancellable_trap(SYS_connect, fd, (intptr_t)address, length));
}

/* The descriptor, buffer and length occupy all three argument registers.
 * Reject unsupported flags here so the kernel never silently ignores them. */
static ssize_t socket_transfer(int operation, int fd, const void *buffer, size_t length, int flags)
{
    if (flags != 0)
    {
        errno = EOPNOTSUPP;
        return -1;
    }

    return syscall_result(nanos_cancellable_trap(operation, fd, (intptr_t)buffer, (intptr_t)length));
}

ssize_t send(int fd, const void *buffer, size_t length, int flags)
{
    return socket_transfer(SYS_send, fd, buffer, length, flags);
}

ssize_t recv(int fd, void *buffer, size_t length, int flags)
{
    return socket_transfer(SYS_recv, fd, buffer, length, flags);
}

int resolve_ipv4(const char *name, struct in_addr *address)
{
    if (name == NULL || address == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    /* Inspect one extra byte to distinguish a valid maximum-length name
     * from an overlong one without scanning the entire input. */
    const size_t length = strnlen(name, NANOS_DNS_NAME_MAX + 1);

    if (length > NANOS_DNS_NAME_MAX)
    {
        errno = ENAMETOOLONG;
        return -1;
    }

    return syscall_result(nanos_cancellable_trap(SYS_resolve_ipv4, (intptr_t)name, (intptr_t)length, (intptr_t)address));
}

off_t _lseek(int fd, off_t offset, int whence)
{
    return syscall_result(_syscall_(SYS_lseek, (intptr_t)fd, (intptr_t)offset, (intptr_t)whence));
}

/* Both traps validate and write the caller's buffer directly, so an
 * inaccessible fractional field must be detected before either store. */
_Static_assert(sizeof(time_t) == sizeof(long) || sizeof(time_t) == sizeof(int64_t), "unsupported Navy time_t width");
_Static_assert(offsetof(struct timeval, tv_usec) == sizeof(time_t) && sizeof(suseconds_t) == sizeof(long), "unsupported Navy timeval layout");
_Static_assert(offsetof(struct timespec, tv_nsec) == sizeof(time_t) && sizeof(((struct timespec *)0)->tv_nsec) == sizeof(long),
               "unsupported Navy timespec layout");

int _gettimeofday(struct timeval *tv, void *tz)
{
    return syscall_result(_syscall_(SYS_gettimeofday, (intptr_t)tv, (intptr_t)tz, NAVY_CLOCK_LAYOUT));
}

time_t _time(time_t *t)
{
    struct timeval tv;

    if (_gettimeofday(&tv, NULL) < 0)
    {
        return (time_t)-1;
    }

    if (t)
    {
        *t = tv.tv_sec;
    }

    return tv.tv_sec;
}

int clock_gettime(clockid_t clock_id, struct timespec *tp)
{
    int ret;

    if (tp == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    ret = _syscall_(SYS_clock_gettime, (intptr_t)clock_id, (intptr_t)tp, NAVY_CLOCK_LAYOUT);

    if (ret < 0)
    {
        errno = -ret;
        return -1;
    }

    return ret;
}

int clock_getres(clockid_t clock_id, struct timespec *res)
{
    if (clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC)
    {
        errno = EINVAL;
        return -1;
    }

    if (res)
    {
        /*
         * Both Nanos-lite clocks are delivered in whole microseconds.  Report the
         * same resolution for realtime and monotonic clocks.
         */
        res->tv_sec = 0;
        res->tv_nsec = 1000;
    }

    return 0;
}

int _execve(const char *fname, char *const argv[], char *const envp[])
{
    int ret = _syscall_(SYS_execve, (intptr_t)fname, (intptr_t)argv, (intptr_t)envp);

    if (ret < 0)
    {
        errno = -ret;
        return -1;
    }

    return 0; // execve success should not return
}

/*
 * Fill POSIX metadata for an open descriptor.
 */
int _fstat(int fd, struct stat *buf)
{
    NanosStat nanos;
    int ret;

    if (buf == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    /*
     * Pass a NanosStat scratch object to the kernel instead of the caller's
     * struct stat.  This is the key libc/kernel split: Nanos-lite fills only the
     * stable syscall ABI, and this wrapper adapts it to newlib after the trap
     * returns.
     */
    ret = syscall_ret_errno(_syscall_(SYS_fstat, (intptr_t)fd, (intptr_t)&nanos, 0), EBADF);

    if (ret < 0)
    {
        return ret;
    }

    nanos_stat_to_newlib(buf, &nanos);
    return 0;
}

/*
 * Fill POSIX metadata for a pathname.
 */
int _stat(const char *fname, struct stat *buf)
{
    NanosStat nanos;
    int ret;

    if (buf == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    /*
     * Keep pathname lookup in the kernel, but keep newlib's struct stat layout
     * in user space.  If newlib changes field sizes later, this translation
     * layer is the only place that should need to change.
     */
    ret = syscall_ret_errno(_syscall_(SYS_stat, (intptr_t)fname, (intptr_t)&nanos, 0), ENOENT);

    if (ret < 0)
    {
        return ret;
    }

    nanos_stat_to_newlib(buf, &nanos);
    return 0;
}

/*
 * Create a directory through the appended POSIX filesystem syscall.
 */
int _mkdir(const char *path, mode_t mode)
{
    return syscall_ret_errno(_syscall_(SYS_mkdir, (intptr_t)path, (intptr_t)mode, 0), EIO);
}

int _kill(int pid, int sig)
{
    (void)pid;
    (void)sig;
    errno = ENOTSUP;
    return -1;
}

pid_t _getpid()
{
    return syscall_result(_syscall_(SYS_getpid, 0, 0, 0));
}

pid_t _fork()
{
    return syscall_result(navy_fork());
}

pid_t vfork()
{
    /* A full fork preserves vfork's required parent/child separation safely. */
    return _fork();
}

int _link(const char *d, const char *n)
{
    (void)d;
    (void)n;
    errno = ENOSYS;
    return -1;
}

/*
 * Remove a regular filesystem entry.
 */
int _unlink(const char *n)
{
    return syscall_ret_errno(_syscall_(SYS_unlink, (intptr_t)n, 0, 0), ENOENT);
}

/*
 * Rename a filesystem entry.
 */
int _rename(const char *old_path, const char *new_path)
{
    return syscall_ret_errno(_syscall_(SYS_rename, (intptr_t)old_path, (intptr_t)new_path, 0), EIO);
}

/*
 * Remove an empty directory.
 */
int rmdir(const char *path)
{
    return syscall_ret_errno(_syscall_(SYS_rmdir, (intptr_t)path, 0, 0), ENOTEMPTY);
}

/*
 * Resize a regular file by pathname.
 */
int truncate(const char *path, off_t length)
{
    return syscall_ret_errno(_syscall_(SYS_truncate, (intptr_t)path, (intptr_t)length, 0), EIO);
}

/*
 * Resize an open regular file.
 */
int ftruncate(int fd, off_t length)
{
    return syscall_ret_errno(_syscall_(SYS_ftruncate, (intptr_t)fd, (intptr_t)length, 0), EBADF);
}

/*
 * Provide the BSD/newlib getdents hook used by readdir().
 */
int getdents(int fd, void *buf, int count)
{
    NanosDirent nanos;
    int ret;
    int packed;

    if (buf == NULL || count <= 0)
    {
        errno = EINVAL;
        return -1;
    }

    /*
     * Request one kernel ABI record at a time.  This avoids losing directory
     * entries when a future libc dirent layout is larger than expected: Nanos-lite
     * advances its directory iterator only for the single record that libos is
     * about to repack into the caller's buffer.
     */
    ret = syscall_ret_errno(_syscall_(SYS_getdents, (intptr_t)fd, (intptr_t)&nanos, (intptr_t)sizeof(nanos)), EBADF);

    if (ret <= 0)
    {
        return ret;
    }

    packed = nanos_dirents_to_newlib(buf, count, &nanos, ret);

    if (packed < 0)
    {
        errno = EINVAL;
        return -1;
    }

    return packed;
}

pid_t _wait(int *status)
{
    return waitpid(-1, status, 0);
}

pid_t waitpid(pid_t pid, int *status, int options)
{
    return syscall_result(nanos_cancellable_trap(SYS_wait, (intptr_t)pid, (intptr_t)status, options));
}

clock_t _times(struct tms *buf)
{
    /* A wrapping elapsed word can look just like a negative errno on a
     * 32-bit guest. Request a separate status and specify the units so
     * the kernel can convert its 64-bit counters before narrowing them. */
    _Static_assert(1000000u % CLOCKS_PER_SEC == 0, "Newlib ticks must divide the kernel microsecond timebase");
    _Static_assert(sizeof(clock_t) == sizeof(uintptr_t), "the times ABI uses native-width counters");
    uintptr_t elapsed;
    if (syscall_result(_syscall_(SYS_times, (intptr_t)buf, (intptr_t)&elapsed, 1000000u / CLOCKS_PER_SEC)) < 0)
    {
        return (clock_t)-1;
    }

    return (clock_t)elapsed;
}

int pipe(int pipefd[2])
{
    return syscall_result(_syscall_(SYS_pipe2, (intptr_t)pipefd, 0, 0));
}

int pipe2(int pipefd[2], int flags)
{
    return syscall_result(_syscall_(SYS_pipe2, (intptr_t)pipefd, flags, 0));
}

int dup(int oldfd)
{
    return syscall_result(_syscall_(SYS_dup, oldfd, 0, 0));
}

int dup2(int oldfd, int newfd)
{
    return syscall_result(_syscall_(SYS_dup2, oldfd, newfd, 0));
}

int _fcntl(int fd, int command, int argument)
{
    return syscall_result(_syscall_(SYS_fcntl, fd, command, argument));
}

int fcntl(int fd, int command, ...)
{
    int argument = 0;

    /* Getter calls have no third argument; reading an absent vararg is invalid. */
    switch (command)
    {
    case F_DUPFD:
    case F_DUPFD_CLOEXEC:
    case F_SETFD:
    case F_SETFL:
    {
        va_list args;
        va_start(args, command);
        argument = va_arg(args, int);
        va_end(args);
        break;
    }

    case F_GETFD:
    case F_GETFL:
        break;

    default:
        errno = EINVAL;
        return -1;
    }

    return _fcntl(fd, command, argument);
}

int memfd_create(const char *name, unsigned int flags)
{
    return syscall_result(_syscall_(SYS_memfd_create, (intptr_t)name, flags, 0));
}

void *mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset)
{
    if (offset < 0)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }

    const NanosMmapRequest request = {
        .version = NANOS_MMAP_VERSION,
        .size = sizeof(NanosMmapRequest),
        .address = (uintptr_t)address,
        .length = length,
        .offset = (uint64_t)offset,
        .protection = protection,
        .flags = flags,
        .fd = fd,
        .reserved = 0,
    };

    return (void *)syscall_result(_syscall_(SYS_mmap, (intptr_t)&request, sizeof(request), 0));
}

int munmap(void *address, size_t length)
{
    return syscall_result(_syscall_(SYS_munmap, (intptr_t)address, length, 0));
}

ssize_t readlink(const char *pathname, char *buf, size_t bufsiz)
{
    (void)pathname;
    (void)buf;
    (void)bufsiz;
    errno = ENOSYS;
    return -1;
}

int symlink(const char *target, const char *linkpath)
{
    (void)target;
    (void)linkpath;
    errno = ENOSYS;
    return -1;
}

int ioctl(int fd, unsigned long request, ...)
{
    /* Unknown requests may have no argument. Let the kernel distinguish a
     * bad descriptor from an unsupported request without consuming a vararg. */
    intptr_t argument = 0;
    va_list args;
    va_start(args, request);

    switch (request)
    {
    case AUDIO_SET_CONFIG:
    {
        argument = (intptr_t)va_arg(args, AudioConfig *);
        break;
    }

    case FRAMEBUFFER_GET_INFO:
    {
        argument = (intptr_t)va_arg(args, FramebufferInfo *);
        break;
    }

    case FRAMEBUFFER_SET_CURSOR:
    case SYNTH_GET_PENDING:
    case SYNTH_SET_PORT:
    case SYNTH_SET_SAMPLE_RATE:
    {
        argument = (intptr_t)va_arg(args, uint32_t *);
        break;
    }
    }

    va_end(args);

    return syscall_result(_syscall_(SYS_ioctl, fd, (intptr_t)request, argument));
}
