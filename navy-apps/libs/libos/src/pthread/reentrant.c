/* Select Newlib's declarations for the underscored libos entry points. */
#define _LIBC
#include <errno.h>
#include <reent.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <unistd.h>

int _open(const char *path, int flags, mode_t mode);
int _fcntl(int fd, int command, int argument);

/* The low-level libos calls already set the current thread's errno. An
 * explicit _r caller may pass a different reent. Preserve the caller's errno
 * in that case and forward only the error to the requested context. */
#define RETURN_REENT(call, failure) \
    do \
    { \
        struct _reent *current = _REENT; \
        int saved_errno = _REENT_ERRNO(current); \
        __typeof__(call) result = (call); \
        if (current != context) \
        { \
            if (result == (failure)) \
            { \
                _REENT_ERRNO(context) = _REENT_ERRNO(current); \
            } \
            _REENT_ERRNO(current) = saved_errno; \
        } \
        return result; \
    } while (0)

int _open_r(struct _reent *context, const char *path, int flags, int mode)
{
    RETURN_REENT(_open(path, flags, mode), -1);
}

int _close_r(struct _reent *context, int fd)
{
    RETURN_REENT(_close(fd), -1);
}

_ssize_t _read_r(struct _reent *context, int fd, void *buf, size_t size)
{
    RETURN_REENT(_read(fd, buf, size), -1);
}

_ssize_t _write_r(struct _reent *context, int fd, const void *buf, size_t size)
{
    RETURN_REENT(_write(fd, buf, size), -1);
}

_off_t _lseek_r(struct _reent *context, int fd, _off_t offset, int whence)
{
    RETURN_REENT(_lseek(fd, offset, whence), -1);
}

int _fcntl_r(struct _reent *context, int fd, int command, int argument)
{
    RETURN_REENT(_fcntl(fd, command, argument), -1);
}

int _isatty_r(struct _reent *context, int fd)
{
    RETURN_REENT(_isatty(fd), 0);
}

int _stat_r(struct _reent *context, const char *path, struct stat *buf)
{
    RETURN_REENT(_stat(path, buf), -1);
}

int _fstat_r(struct _reent *context, int fd, struct stat *buf)
{
    RETURN_REENT(_fstat(fd, buf), -1);
}

int _mkdir_r(struct _reent *context, const char *path, int mode)
{
    RETURN_REENT(_mkdir(path, mode), -1);
}

int _link_r(struct _reent *context, const char *old_path, const char *new_path)
{
    RETURN_REENT(_link(old_path, new_path), -1);
}

int _rename_r(struct _reent *context, const char *old_path, const char *new_path)
{
    RETURN_REENT(_rename(old_path, new_path), -1);
}

int _remove_r(struct _reent *context, const char *path)
{
    RETURN_REENT(remove(path), -1);
}

int _unlink_r(struct _reent *context, const char *path)
{
    RETURN_REENT(_unlink(path), -1);
}

int _execve_r(struct _reent *context, const char *path, char *const argv[], char *const envp[])
{
    RETURN_REENT(_execve(path, argv, envp), -1);
}

int _fork_r(struct _reent *context)
{
    RETURN_REENT(_fork(), -1);
}

int _wait_r(struct _reent *context, int *status)
{
    RETURN_REENT(_wait(status), -1);
}

int _kill_r(struct _reent *context, int pid, int sig)
{
    RETURN_REENT(_kill(pid, sig), -1);
}

int _getpid_r(struct _reent *context)
{
    RETURN_REENT(_getpid(), -1);
}

int _gettimeofday_r(struct _reent *context, struct timeval *tv, void *tz)
{
    RETURN_REENT(_gettimeofday(tv, tz), -1);
}

clock_t _times_r(struct _reent *context, struct tms *buf)
{
    RETURN_REENT(_times(buf), (clock_t)-1);
}

void *_sbrk_r(struct _reent *context, ptrdiff_t increment)
{
    RETURN_REENT(_sbrk(increment), (void *)-1);
}

int _getentropy_r(struct _reent *context, void *buf, size_t size)
{
    RETURN_REENT(_getentropy(buf, size), -1);
}
