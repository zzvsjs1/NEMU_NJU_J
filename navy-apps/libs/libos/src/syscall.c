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

/** @brief Issue a raw three-argument trap and preserve its pointer-sized result. */
intptr_t _syscall_(intptr_t type, intptr_t a0, intptr_t a1, intptr_t a2)
{
    return nanos_trap(type, a0, a1, a2);
}

/**
 * @brief Translate legacy results, using fallback_errno when the kernel returns a plain -1.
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

/**
 * @brief Translate negated Navy errors while preserving pointer-sized success values.
 * @return -1 with errno set for the reserved error range, otherwise the original guest word.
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

/** @brief Request rescheduling on trap return. The same thread may run again immediately. */
int sched_yield(void)
{
    return syscall_result(_syscall_(SYS_sched_yield, 0, 0, 0));
}

void _exit(int status)
{
    _syscall_(SYS_exit, status, 0, 0);
    while (1)
        ;
}

/**
 * @brief Deliver cancellation at the public POSIX boundary. Newlib calls the _r
 * variants while it owns temporary buffers or reserved FILE slots. Those
 * paths use the raw entries below so a syscall error returns to their
 * cleanup code before the next cancellation point can exit this thread.
 */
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

    // Nonblocking open and close are also used for Newlib's internal
    // cleanup. Only their public POSIX wrappers consume cancellation.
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

    // Use integer addresses because pointer arithmetic beyond the image is
    // undefined. Reject wraparound before a low address can look like a valid
    // break. Compute the negative magnitude without negating PTRDIFF_MIN.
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
    // Direct sbrk callers must serialise with the allocator. Newlib's heap
    // lock is recursive because malloc also calls through this entry point.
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

// The socket calls pass addresses straight to Nanos-lite. Check each
// field used by the kernel so an ABI mismatch fails at compile time, before
// the kernel could interpret the port or address at the wrong offset.
_Static_assert(AF_INET == NANOS_AF_INET && SOCK_STREAM == NANOS_SOCK_STREAM && SOCK_DGRAM == NANOS_SOCK_DGRAM, "socket ABI");
_Static_assert(IPPROTO_TCP == NANOS_IPPROTO_TCP && IPPROTO_UDP == NANOS_IPPROTO_UDP, "IPv4 protocol ABI");
_Static_assert(sizeof(socklen_t) == sizeof(uint32_t), "socket address length ABI");
_Static_assert(sizeof(struct sockaddr_in) == sizeof(NanosSockAddr4), "IPv4 socket address size");
_Static_assert(offsetof(struct sockaddr_in, sin_family) == offsetof(NanosSockAddr4, family), "IPv4 family offset");
_Static_assert(offsetof(struct sockaddr_in, sin_port) == offsetof(NanosSockAddr4, port), "IPv4 port offset");
_Static_assert(offsetof(struct sockaddr_in, sin_addr) == offsetof(NanosSockAddr4, address), "IPv4 address offset");
_Static_assert(sizeof(struct in_addr) == sizeof(uint32_t), "IPv4 address size");

int socket(int domain, int type, int protocol)
{
    return syscall_result(_syscall_(SYS_socket, domain, type, protocol));
}

int bind(int fd, const struct sockaddr *address, socklen_t length)
{
    return syscall_result(_syscall_(SYS_bind, fd, (intptr_t)address, length));
}

int listen(int fd, int backlog)
{
    return syscall_result(_syscall_(SYS_listen, fd, backlog, 0));
}

int accept(int fd, struct sockaddr *address, socklen_t *length)
{
    // The kernel checks cancellation before dequeuing a connection. Once a
    // descriptor has been returned, the caller must first take ownership.
    return syscall_result(nanos_cancellable_trap(SYS_accept, fd, (intptr_t)address, (intptr_t)length));
}

int connect(int fd, const struct sockaddr *address, socklen_t length)
{
    return syscall_result(nanos_cancellable_trap(SYS_connect, fd, (intptr_t)address, length));
}

/**
 * @brief The descriptor, buffer and length occupy all three argument registers.
 * Reject unsupported flags here so the kernel never silently ignores them.
 */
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

    // Inspect one extra byte to distinguish a valid maximum-length name
    // from an overlong one without scanning the entire input.
    const size_t length = strnlen(name, NANOS_DNS_NAME_MAX + 1);

    if (length > NANOS_DNS_NAME_MAX)
    {
        errno = ENAMETOOLONG;
        return -1;
    }

    return syscall_result(nanos_cancellable_trap(SYS_getaddrinfo, (intptr_t)name, (intptr_t)length, (intptr_t)address));
}

off_t _lseek(int fd, off_t offset, int whence)
{
    return syscall_result(_syscall_(SYS_lseek, (intptr_t)fd, (intptr_t)offset, (intptr_t)whence));
}

// Both traps validate and write the caller's buffer directly, so an
// inaccessible fractional field must be detected before either store.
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
    if (tp == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    return syscall_result(_syscall_(SYS_clock_gettime, (intptr_t)clock_id, (intptr_t)tp, NAVY_CLOCK_LAYOUT));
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
        // Both Nanos-lite clocks are delivered in whole microseconds.  Report the
        // same resolution for realtime and monotonic clocks.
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

/**
 * @brief Both queries use the same fixed Nanos record. Only libos needs to know
 * the current Newlib struct stat layout.
 */
static int query_stat(int operation, intptr_t target, struct stat *buf, int fallback_errno)
{
    NanosStat nanos;

    if (buf == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    if (syscall_ret_errno(_syscall_(operation, target, (intptr_t)&nanos, 0), fallback_errno) < 0)
    {
        return -1;
    }

    nanos_stat_to_newlib(buf, &nanos);
    return 0;
}

int _fstat(int fd, struct stat *buf)
{
    return query_stat(SYS_fstat, fd, buf, EBADF);
}

int _stat(const char *fname, struct stat *buf)
{
    return query_stat(SYS_stat, (intptr_t)fname, buf, ENOENT);
}

/** @brief Create a directory through the appended POSIX filesystem syscall. */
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
    // A full fork preserves vfork's required parent/child separation safely.
    return _fork();
}

int _link(const char *d, const char *n)
{
    (void)d;
    (void)n;
    errno = ENOSYS;
    return -1;
}

/** @brief Remove a regular filesystem entry. */
int _unlink(const char *n)
{
    return syscall_ret_errno(_syscall_(SYS_unlink, (intptr_t)n, 0, 0), ENOENT);
}

/** @brief Rename a filesystem entry. */
int _rename(const char *old_path, const char *new_path)
{
    return syscall_ret_errno(_syscall_(SYS_rename, (intptr_t)old_path, (intptr_t)new_path, 0), EIO);
}

/** @brief Remove an empty directory. */
int rmdir(const char *path)
{
    return syscall_ret_errno(_syscall_(SYS_rmdir, (intptr_t)path, 0, 0), ENOTEMPTY);
}

/** @brief Resize a regular file by pathname. */
int truncate(const char *path, off_t length)
{
    return syscall_ret_errno(_syscall_(SYS_truncate, (intptr_t)path, (intptr_t)length, 0), EIO);
}

/** @brief Resize an open regular file. */
int ftruncate(int fd, off_t length)
{
    return syscall_ret_errno(_syscall_(SYS_ftruncate, (intptr_t)fd, (intptr_t)length, 0), EBADF);
}

/** @brief Provide the BSD/newlib getdents hook used by readdir(). */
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

    // Request one record so the kernel advances its cursor only for the entry
    // libos is about to repack. Newlib and Nanos directory records can differ in size.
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

/** @brief Wait for any child and optionally store its encoded exit status. */
pid_t _wait(int *status)
{
    return waitpid(-1, status, 0);
}

/**
 * @brief Wait at a cancellation point for a matching child to exit.
 * @param pid A positive child PID or -1 for any child.
 * @param[out] status Optional destination for the encoded exit status.
 * @param options Zero to wait or WNOHANG to probe once.
 * @return The reaped PID, zero for a non-blocking miss or -1 with errno set.
 */
pid_t waitpid(pid_t pid, int *status, int options)
{
    return syscall_result(nanos_cancellable_trap(SYS_waitpid, (intptr_t)pid, (intptr_t)status, options));
}

clock_t _times(struct tms *buf)
{
    // A wrapping elapsed word can look just like a negative errno on a
    // 32-bit guest. Request a separate status and specify the units so
    // the kernel can convert its 64-bit counters before narrowing them.
    _Static_assert(1000000u % CLOCKS_PER_SEC == 0, "Newlib ticks must divide the kernel microsecond timebase");
    _Static_assert(sizeof(clock_t) == sizeof(uintptr_t), "the times ABI uses native-width counters");
    uintptr_t elapsed;
    if (syscall_result(_syscall_(SYS_times, (intptr_t)buf, (intptr_t)&elapsed, 1000000u / CLOCKS_PER_SEC)) < 0)
    {
        return (clock_t)-1;
    }

    return (clock_t)elapsed;
}

int pipe2(int pipefd[2], int flags)
{
    return syscall_result(_syscall_(SYS_pipe2, (intptr_t)pipefd, flags, 0));
}

int pipe(int pipefd[2])
{
    return pipe2(pipefd, 0);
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

    // Getter calls have no third argument. Reading an absent vararg is invalid.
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
    // Unknown requests may have no argument. Let the kernel distinguish a
    // bad descriptor from an unsupported request without consuming a vararg.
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
