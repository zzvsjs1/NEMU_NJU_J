/// @file
/// @brief Descriptor tables, open descriptions and the Nanos filesystem interface.

#pragma once

#include <common.h>
#include <nanos_syscall_abi.h>

#ifndef SEEK_SET
enum
{
    SEEK_SET,
    SEEK_CUR,
    SEEK_END
};
#endif

/// Number of descriptor slots in each process, including the three standard streams.
#define FS_MAX_DESCRIPTORS 128

/// Maximum diagnostic label length in bytes, excluding the terminating NUL.
#define FS_MEMFD_NAME_MAX 249

typedef struct FsOpen FsOpen;

/// A process-local descriptor. Fork and dup share the underlying offset and
/// status flags, while each descriptor retains its own close-on-exec flag.
typedef struct
{
    FsOpen *open;        ///< Referenced open description, or NULL for a free slot.
    unsigned flags;      ///< Descriptor flags, including FD_CLOEXEC.
    unsigned generation; ///< Incremented on close so blocked calls can detect descriptor reuse.
} FsDescriptor;

/// Descriptor table shared by all threads of a process.
typedef struct
{
    FsDescriptor entries[FS_MAX_DESCRIPTORS]; ///< Indexed by the local descriptor number.
} FsProcess;

/**
 * @brief Set up standard streams and restore the previously active descriptor table.
 * @return Zero on success or a negative error after closing any partially allocated streams.
 */
int fs_process_init(FsProcess *process);

/**
 * @brief Copy a descriptor table for fork and retain each referenced open description.
 * @pre The destination is a distinct, unused table.
 */
void fs_process_clone(FsProcess *destination, const FsProcess *source);

/** @brief Close every occupied descriptor, releasing the underlying objects at their last reference. */
void fs_process_close_all(FsProcess *process);

/** @brief Close descriptors marked FD_CLOEXEC after a successful image replacement. */
void fs_process_exec(FsProcess *process);

/** @brief Select the table for subsequent descriptor calls, or the boot table for NULL. */
void fs_process_switch(FsProcess *process);

/** @brief Return the lowest free descriptor sharing the given open description, with FD_CLOEXEC clear. */
int fs_dup(int fd);

/**
 * @brief Replace a descriptor with a duplicate, preserving an equal, valid source and destination.
 * @return The destination descriptor on success or a negative error.
 */
int fs_dup2(int fd, int destination);

/** @brief Duplicate a descriptor, or read and update descriptor and open-description flags. */
int fs_fcntl(int fd, int command, uintptr_t argument);

/** @brief Forward a device request to its handler or return -ENOTTY for an unsupported operation. */
int fs_ioctl(int fd, unsigned long request, void *argument);

/**
 * @brief Create both pipe endpoints, rolling back partial allocations on failure.
 * @param[out] descriptors Read end followed by write end on success.
 * @param flags Combination of O_NONBLOCK and O_CLOEXEC.
 * @return Zero on success or a negative error.
 */
int fs_pipe2(int descriptors[2], int flags);

/**
 * @brief Create an empty memory file with a diagnostic label independent of pathname lookup.
 * @param name NUL-terminated label of at most FS_MEMFD_NAME_MAX bytes before the terminator.
 * @param flags Zero or MFD_CLOEXEC.
 * @return A read/write descriptor or a negative error.
 */
int fs_memfd_create(const char *name, unsigned flags);

/** @brief Check the O_NONBLOCK flag shared by all duplicates of an open description. */
bool fs_is_nonblocking(int fd);

/**
 * @brief Decide whether a stream operation that returned -EAGAIN can wait for readiness.
 * @param fd Descriptor in the active table.
 * @param writing True for a write, false for a read.
 * @param length Requested byte count, including the full size of an atomic pipe write.
 * @note The syscall layer checks O_NONBLOCK separately.
 */
bool fs_would_block(int fd, bool writing, size_t length);

/**
 * @brief Probe readiness for the waiting process, which may differ from the running process.
 * @param process Descriptor table owning the wait.
 * @param fd Descriptor to probe. Negative descriptors are ignored.
 * @param events Requested poll event mask.
 * @param length Required transfer size in bytes, or one for poll.
 * @param group Waiting application's group for input and audio readiness.
 * @return Requested ready bits plus any error, hangup or invalid-descriptor indication.
 */
int fs_poll_events(const FsProcess *process, int fd, int events, size_t length, int group);

#ifdef NANOS_NET
/** @brief Allocate an IPv4 socket and descriptor, releasing the slot if the socket pool is full. */
int fs_socket(int domain, int type, int protocol);

/** @brief Return zero for a socket, -EBADF for a missing descriptor or -ENOTSOCK for another kind. */
int fs_check_socket(int fd);

/** @brief Bind a socket to a local IPv4 address after checking the supplied record size. */
int fs_bind(int fd, const NanosSockAddr4 *address, size_t length);

/** @brief Start listening on a TCP socket or update its backlog. */
int fs_listen(int fd, int backlog);

/**
 * @brief Reserve a descriptor before removing a connection from the listener queue.
 * @return The new descriptor, -EAGAIN for an empty queue or another negative error.
 */
int fs_accept(int fd, NanosSockAddr4 *peer);

/** @brief Attempt a connection once. The syscall layer handles waiting and retries. */
int fs_connect(int fd, const NanosSockAddr4 *address, size_t length);

/** @brief Make one send attempt and return the accepted byte count or a negative error. */
intptr_t fs_send(int fd, const void *buffer, size_t length);

/** @brief Make one receive attempt and return the received byte count or a negative error. */
intptr_t fs_recv(int fd, void *buffer, size_t length);
#endif

/**
 * @brief Validate a memory-file range and retain its object independently of the descriptor.
 * @param fd Open memory-file descriptor.
 * @param offset Page-aligned byte offset from the start of the file.
 * @param length Non-zero byte count within the current file size.
 * @param prot Requested read and write access bits.
 * @param[out] object Retained object on success. Pair with fs_memfd_release().
 * @return Zero on success or a negative error.
 */
int fs_memfd_acquire(int fd, size_t offset, size_t length, int prot, void **object);

/**
 * @brief Look up a backing page by file-relative page index, returning NULL outside the file.
 * @note The VM layer must retain each physical page separately before installing it.
 */
void *fs_memfd_page(void *object, size_t index);

/** @brief Retain a further mapping reference, for example when a mapping is cloned or split. */
void fs_memfd_retain(void *object);

/** @brief Drop one mapping reference and free the object if no other owner remains. */
void fs_memfd_release(void *object);

/**
 * @brief Open a special device or a regular backend path.
 * @param pathname Absolute or application-relative name, normalised before backend lookup.
 * @param flags Access mode and creation, status or descriptor flags.
 * @param mode Accepted for ABI compatibility and currently ignored.
 * @return A descriptor or a negative error.
 */
int fs_open(const char *pathname, int flags, int mode);

/**
 * @brief Read once, advancing the shared offset for regular and memory files.
 * @return Byte count or a negative error encoded in size_t. A stream may report -EAGAIN.
 */
size_t fs_read(int fd, void *buf, size_t len);

/**
 * @brief Write once, leaving special-device offsets under explicit seek control.
 * @return Accepted byte count or a negative error encoded in size_t. A short write is final for this call.
 */
size_t fs_write(int fd, const void *buf, size_t len);

/**
 * @brief Change the shared file position. Directories support only a rewind to zero.
 * @return New byte offset or a negative error encoded in size_t. Pipes and sockets report -ESPIPE.
 */
size_t fs_lseek(int fd, size_t offset, int whence);

/** @brief Release a descriptor, invalidating waits that refer to its previous generation. */
int fs_close(int fd);

/** @brief Fill a fixed-width NanosStat record by pathname. */
int fs_stat(const char *pathname, NanosStat *buf);

/** @brief Fill a fixed-width NanosStat record from an open descriptor. */
int fs_fstat(int fd, NanosStat *buf);

/**
 * @brief Read whole NanosDirent records from the shared directory cursor.
 * @return Bytes copied, zero at the end of the directory or -1 on failure before the first record.
 */
int fs_getdents(int fd, void *buf, int len);

/** @brief Resize a writable regular or memory file. A mapped memory file cannot shrink. */
int fs_ftruncate(int fd, size_t size);

/** @brief Resize a regular file by pathname and publish its new size to other open handles. */
int fs_truncate(const char *pathname, size_t size);

/** @brief Remove a regular file, rejecting a busy card entry. */
int fs_unlink(const char *pathname);

/** @brief Create a directory. The backend does not persist Unix permission bits. */
int fs_mkdir(const char *pathname, int mode);

/** @brief Remove an empty directory, rejecting a busy card entry. */
int fs_rmdir(const char *pathname);

/** @brief Rename a file or directory within one writable volume. */
int fs_rename(const char *old_path, const char *new_path);
