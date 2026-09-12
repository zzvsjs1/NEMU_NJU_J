#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <reent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

#ifndef __NAVY_CXX_RUNTIME__
#error "The POSIX adapter belongs to the optional Navy C++ runtime"
#endif

/*
 * Newlib supplies the public stat/read/write/close connectors. These remaining
 * services use libos's established Nanos ABI, so the modern runtime does not
 * duplicate syscall numbers or expose its libc structures to the kernel.
 */
int _mkdir(const char *path, mode_t mode);
int _rename(const char *old_path, const char *new_path);
int getdents(int fd, void *buffer, int length);

struct navy_directory
{
    int fd;
    struct dirent entry;
};

DIR *fdopendir(int fd)
{
    struct stat status;

    if (fstat(fd, &status) < 0)
    {
        return NULL;
    }

    if (!S_ISDIR(status.st_mode))
    {
        errno = ENOTDIR;
        return NULL;
    }

    const int flags = fcntl(fd, F_GETFL);

    if (flags < 0)
    {
        return NULL;
    }

    if ((flags & O_ACCMODE) != O_RDONLY)
    {
        errno = EBADF;
        return NULL;
    }

    DIR *directory = calloc(1, sizeof(*directory));

    if (directory == NULL)
    {
        errno = ENOMEM;
        return NULL;
    }

    /* Ownership transfers only after validation and allocation both succeed. */
    directory->fd = fd;
    return directory;
}

DIR *opendir(const char *path)
{
    const int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);

    if (fd < 0)
    {
        return NULL;
    }

    DIR *directory = fdopendir(fd);

    if (directory == NULL)
    {
        const int error = errno;
        close(fd);
        errno = error;
    }

    return directory;
}

struct dirent *readdir(DIR *directory)
{
    if (directory == NULL)
    {
        errno = EBADF;
        return NULL;
    }

    /*
     * libos fetches exactly one Nanos record and translates it into this
     * sysroot's layout. End-of-directory leaves errno untouched, as required
     * by callers that distinguish exhaustion from failure using errno.
     */
    struct dirent next;
    memset(&next, 0, sizeof(next));
    const int length = getdents(directory->fd, &next, sizeof(next));

    if (length <= 0)
    {
        return NULL;
    }

    /* Preserve the previous cookie if an additional read reaches the end. */
    directory->entry = next;
    return &directory->entry;
}

int readdir_r(DIR *restrict directory, struct dirent *restrict entry, struct dirent **restrict result)
{
    if (entry == NULL || result == NULL)
    {
        return EINVAL;
    }

    const int saved_errno = errno;
    errno = 0;
    struct dirent *next = readdir(directory);
    const int error = errno;
    errno = saved_errno;
    *result = NULL;

    if (next != NULL)
    {
        memcpy(entry, next, sizeof(*entry));
        *result = entry;
    }

    return error;
}

int dirfd(DIR *directory)
{
    if (directory == NULL)
    {
        errno = EBADF;
        return -1;
    }

    return directory->fd;
}

int closedir(DIR *directory)
{
    if (directory == NULL)
    {
        errno = EBADF;
        return -1;
    }

    const int result = close(directory->fd);
    free(directory);
    return result;
}

int fdclosedir(DIR *directory)
{
    const int fd = dirfd(directory);

    if (fd >= 0)
    {
        free(directory);
    }

    return fd;
}

void rewinddir(DIR *directory)
{
    if (directory == NULL)
    {
        errno = EBADF;
        return;
    }

    /* The kernel supports directory seek-to-zero, resetting its iterator. */
    if (lseek(directory->fd, 0, SEEK_SET) >= 0)
    {
        memset(&directory->entry, 0, sizeof(directory->entry));
    }
}

long telldir(DIR *directory)
{
    if (directory == NULL)
    {
        errno = EBADF;
        return -1;
    }

    return directory->entry.d_off;
}

void seekdir(DIR *directory, long position)
{
    if (directory == NULL || position < 0)
    {
        errno = directory == NULL ? EBADF : EINVAL;
        return;
    }

    if (lseek(directory->fd, 0, SEEK_SET) < 0)
    {
        return;
    }

    memset(&directory->entry, 0, sizeof(directory->entry));

    /*
     * Nanos accepts only seek-to-zero on directories. Replay entries until a
     * previously returned cookie is reached, rather than pretending a byte
     * offset can be passed to the kernel as an arbitrary directory position.
     */
    while (directory->entry.d_off < position)
    {
        const int saved_errno = errno;
        errno = 0;

        if (readdir(directory) == NULL)
        {
            if (errno == 0)
            {
                errno = EINVAL;
            }

            return;
        }

        errno = saved_errno;
    }

    if (directory->entry.d_off != position)
    {
        errno = EINVAL;
    }
}

int _isatty(int fd)
{
    struct stat status;

    if (fstat(fd, &status) < 0)
    {
        return 0;
    }

    if (!S_ISCHR(status.st_mode))
    {
        errno = ENOTTY;
        return 0;
    }

    return 1;
}

int mkdir(const char *path, mode_t mode)
{
    return _mkdir(path, mode);
}

int lstat(const char *restrict path, struct stat *restrict status)
{
    /* Nanos has no symbolic links, so stat and lstat observe the same entry. */
    return stat(path, status);
}

int rename(const char *old_path, const char *new_path)
{
    /* Stock Newlib otherwise emulates this with unsupported hard links. */
    return _rename(old_path, new_path);
}

int _rename_r(struct _reent *reent, const char *old_path, const char *new_path)
{
    const int result = rename(old_path, new_path);

    if (result < 0)
    {
        _REENT_ERRNO(reent) = errno;
    }

    return result;
}

int remove(const char *path)
{
    struct stat status;

    if (stat(path, &status) < 0)
    {
        return -1;
    }

    /* Newlib's generic remove only unlinks files; directories require rmdir. */
    return S_ISDIR(status.st_mode) ? rmdir(path) : unlink(path);
}

int _remove_r(struct _reent *reent, const char *path)
{
    const int result = remove(path);

    if (result < 0)
    {
        _REENT_ERRNO(reent) = errno;
    }

    return result;
}

char *getcwd(char *buffer, size_t size)
{
    /* Nanos resolves all relative paths from the fixed root directory. */
    if (buffer != NULL && size == 0)
    {
        errno = EINVAL;
        return NULL;
    }

    if (buffer == NULL && size == 0)
    {
        size = 2;
    }

    if (size < 2)
    {
        errno = ERANGE;
        return NULL;
    }

    if (buffer == NULL)
    {
        buffer = malloc(size);

        if (buffer == NULL)
        {
            errno = ENOMEM;
            return NULL;
        }
    }

    memcpy(buffer, "/", 2);
    return buffer;
}

int chdir(const char *path)
{
    if (path == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    if (strcmp(path, "/") == 0 || strcmp(path, ".") == 0)
    {
        return 0;
    }

    /* A new cwd would require changing every pathname syscall and exec ABI. */
    errno = ENOSYS;
    return -1;
}

int chmod(const char *path, mode_t mode)
{
    (void)path;
    (void)mode;
    errno = ENOSYS;
    return -1;
}

int fchmod(int fd, mode_t mode)
{
    (void)fd;
    (void)mode;
    errno = ENOSYS;
    return -1;
}

int utime(const char *path, const struct utimbuf *times)
{
    (void)path;
    (void)times;
    errno = ENOSYS;
    return -1;
}

int fchmodat(int fd, const char *path, mode_t mode, int flags)
{
    (void)fd;
    (void)path;
    (void)mode;
    (void)flags;
    errno = ENOSYS;
    return -1;
}

long pathconf(const char *path, int name)
{
    // Nanos has no path-configuration query. Consumers such as filesystem's
    // current_path can fall back to a growable buffer after this failure.
    (void)path;
    (void)name;
    errno = ENOSYS;
    return -1;
}

int _getentropy(void *buffer, size_t length)
{
    // No entropy device exists in this profile. Never manufacture randomness
    // for callers such as random_device which rely on the OS entropy contract.
    (void)buffer;
    (void)length;
    errno = ENOSYS;
    return -1;
}
