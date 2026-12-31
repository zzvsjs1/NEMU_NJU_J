#pragma once

#include <fs.h>
#include <memory.h>
#include "fs/backend.h"

/* These values match Navy newlib's public descriptor ABI on every ISA. */
enum
{
    FS_O_RDONLY = 0,
    FS_O_WRONLY = 1,
    FS_O_RDWR = 2,
    FS_O_ACCMODE = 3,
    FS_O_APPEND = 0x0008,
    FS_O_CREAT = 0x0200,
    FS_O_TRUNC = 0x0400,
    FS_O_EXCL = 0x0800,
    FS_O_NONBLOCK = 0x4000,
    FS_O_CLOEXEC = 0x40000,
    FS_O_DIRECTORY = 0x200000,
    FS_FD_CLOEXEC = 1,
    FS_ENOENT = 2,
    FS_EIO = 5,
    FS_EBADF = 9,
    FS_EAGAIN = 11,
    FS_ENOMEM = 12,
    FS_EACCES = 13,
    FS_EFAULT = 14,
    FS_EBUSY = 16,
    FS_EEXIST = 17,
    FS_EXDEV = 18,
    FS_ENOTDIR = 20,
    FS_EISDIR = 21,
    FS_EINVAL = 22,
    FS_ENFILE = 23,
    FS_EMFILE = 24,
    FS_ENOTTY = 25,
    FS_EFBIG = 27,
    FS_ENOSPC = 28,
    FS_ESPIPE = 29,
    FS_EROFS = 30,
    FS_EPIPE = 32,
};

typedef enum
{
    OPEN_NONE,
    OPEN_REGULAR,
    OPEN_DIRECTORY,
    OPEN_SPECIAL,
    OPEN_PIPE_READ,
    OPEN_PIPE_WRITE,
    OPEN_MEMORY,
    OPEN_SOCKET,
} OpenKind;

typedef struct FsPipe FsPipe;
typedef struct FsMemoryFile FsMemoryFile;

struct FsOpen
{
    OpenKind kind;
    unsigned references;
    size_t offset;
    int flags;
    int readable;
    int writable;
    int special;
    FsMetadata metadata;
    FsFile file;
    FsDir dir;
    FsPipe *pipe;
    FsMemoryFile *memory;

#ifdef NANOS_NET
    /* dup() and fork() share this connection until the last reference closes. */
    struct NetSocket *socket;
#endif
};

FsPipe *fs_pipe_new(void);
void fs_pipe_close(FsPipe *pipe, bool writing);
size_t fs_pipe_read(FsPipe *pipe, void *buffer, size_t length);
size_t fs_pipe_write(FsPipe *pipe, const void *buffer, size_t length);
bool fs_pipe_blocked(const FsPipe *pipe, bool writing, size_t length);
int fs_pipe_events(const FsPipe *pipe, bool writing, size_t length);

FsMemoryFile *fs_memory_new(void);
void fs_memory_close(FsMemoryFile *file);
size_t fs_memory_size(const FsMemoryFile *file);
int fs_memory_resize(FsMemoryFile *file, size_t length);
size_t fs_memory_read(FsMemoryFile *file, size_t offset, void *buffer, size_t length);
size_t fs_memory_write(FsMemoryFile *file, size_t offset, const void *buffer, size_t length);
