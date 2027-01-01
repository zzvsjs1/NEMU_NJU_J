#pragma once

#include <fs.h>
#include <memory.h>
#include "fs/backend.h"

// These values match Navy newlib's public descriptor ABI on every ISA.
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
    FS_EEXIST = 17, // Exclusive creation found an existing file.
    FS_EXDEV = 18,
    FS_ENOTDIR = 20, // A directory was requested for a non-directory path.
    FS_EISDIR = 21, // A byte read targeted a directory.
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

// Selects which backing fields and final-close operation belong to an open description.
typedef enum
{
    OPEN_NONE,       // Vacant entry in the system-wide open-description pool.
    OPEN_REGULAR,    // File with a backend handle and a shared byte offset.
    OPEN_DIRECTORY,  // Directory with a shared iterator and rewind cookie.
    OPEN_SPECIAL,    // Device callbacks selected by the special-file index.
    OPEN_PIPE_READ,  // Read endpoint, retained until its final descriptor closes.
    OPEN_PIPE_WRITE, // Write endpoint, whose final close makes EOF observable after draining.
    OPEN_MEMORY,     // Page-backed file that can outlive its descriptor through mappings.
    OPEN_SOCKET,     // Connection shared by all descriptors referring to this entry.
} OpenKind;

typedef struct FsPipe FsPipe;
typedef struct FsMemoryFile FsMemoryFile;

struct FsOpen
{
    OpenKind kind;
    unsigned references; // Occupied descriptor slots across all processes, including duplicates.
    size_t offset;       // Shared file position or directory cookie.
    int flags;           // Shared status flags. FD_CLOEXEC stays in FsDescriptor.
    int readable;
    int writable;
    int special;
    FsMetadata metadata;
    FsFile file;
    FsDir dir;
    FsPipe *pipe;
    FsMemoryFile *memory;

#ifdef NANOS_NET
    // dup() and fork() share this connection until the last reference closes.
    struct NetSocket *socket;
#endif
};

/** @brief Reserve one pipe with a read end and a write end, returning NULL if the pool is full. */
FsPipe *fs_pipe_new(void);

/** @brief Close one pipe endpoint after its final descriptor reference is gone. */
void fs_pipe_close(FsPipe *pipe, bool writing);

/** @brief Read available bytes or return -FS_EAGAIN while an empty pipe still has a writer. */
size_t fs_pipe_read(FsPipe *pipe, void *buffer, size_t length);

/**
 * @brief Write an entire request up to one pipe capacity or a prefix of a larger request.
 * @return Bytes written, -FS_EAGAIN for insufficient room or -FS_EPIPE when no reader remains, encoded in size_t.
 */
size_t fs_pipe_write(FsPipe *pipe, const void *buffer, size_t length);

/** @brief Check whether a live peer could let a pending transfer progress by changing the queue. */
bool fs_pipe_blocked(const FsPipe *pipe, bool writing, size_t length);

/** @brief Return pipe readiness for the requested size, including hangup or a missing reader. */
int fs_pipe_events(const FsPipe *pipe, bool writing, size_t length);

/** @brief Reserve an empty memory file with one open-description reference, or return NULL. */
FsMemoryFile *fs_memory_new(void);

/** @brief Drop an object reference and free its page directories and data pages on final release. */
void fs_memory_close(FsMemoryFile *file);

/** @brief Return the logical file length in bytes, excluding page padding. */
size_t fs_memory_size(const FsMemoryFile *file);

/**
 * @brief Resize a memory file while keeping all surviving page addresses stable.
 * @return Zero on success or a negative error. Failed growth rolls back newly allocated pages.
 */
int fs_memory_resize(FsMemoryFile *file, size_t length);

/** @brief Copy at most the remaining file bytes and return zero at or beyond EOF. */
size_t fs_memory_read(FsMemoryFile *file, size_t offset, void *buffer, size_t length);

/** @brief Extend the file if needed before copying any bytes, rejecting offset overflow. */
size_t fs_memory_write(FsMemoryFile *file, size_t offset, const void *buffer, size_t length);
