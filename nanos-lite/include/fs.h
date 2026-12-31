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


/*
 * Each process owns descriptor numbers, while fork() and dup() share the open
 * descriptions behind them. Offsets and O_NONBLOCK belong to the description;
 * close-on-exec belongs to each individual descriptor.
 */
#define FS_MAX_DESCRIPTORS 128

/* memfd_create accepts a diagnostic label of up to 249 bytes excluding NUL. */
#define FS_MEMFD_NAME_MAX 249

typedef struct FsOpen FsOpen;

typedef struct
{
    FsOpen *open;
    unsigned flags;
    unsigned generation;
} FsDescriptor;

typedef struct
{
    FsDescriptor entries[FS_MAX_DESCRIPTORS];
} FsProcess;

int fs_process_init(FsProcess *process);
void fs_process_clone(FsProcess *destination, const FsProcess *source);
void fs_process_close_all(FsProcess *process);
void fs_process_exec(FsProcess *process);
void fs_process_switch(FsProcess *process);

int fs_dup(int fd);
int fs_dup2(int fd, int destination);
int fs_fcntl(int fd, int command, uintptr_t argument);
int fs_ioctl(int fd, unsigned long request, void *argument);
int fs_pipe2(int descriptors[2], int flags);
int fs_memfd_create(const char *name, unsigned flags);

/*
 * Stream calls return -EAGAIN when they cannot progress. The syscall layer may
 * reschedule and retry a blocking call; O_NONBLOCK callers receive the error.
 */
bool fs_is_nonblocking(int fd);
bool fs_would_block(int fd, bool writing, size_t length);
int fs_poll_events(const FsProcess *process, int fd, int events, size_t length, int group);

#ifdef NANOS_NET
/*
 * Socket operations make a single non-blocking attempt. The syscall layer
 * owns any wait and timeout, even when descriptors share one connection.
 */
int fs_socket(int domain, int type, int protocol);
int fs_check_socket(int fd);
int fs_bind(int fd, const NanosSockAddr4 *address, size_t length);
int fs_listen(int fd, int backlog);
int fs_accept(int fd, NanosSockAddr4 *peer);
int fs_connect(int fd, const NanosSockAddr4 *address, size_t length);
intptr_t fs_send(int fd, const void *buffer, size_t length);
intptr_t fs_recv(int fd, void *buffer, size_t length);
#endif

/*
 * A mapping holds an object reference independently of its descriptor. Page
 * indexes are relative to the memory file, not the requested mapping offset.
 * The VM layer separately retains each mapped physical page before installing
 * it, and releases both page and object references when unmapping or exiting.
 */
int fs_memfd_acquire(int fd, size_t offset, size_t length, int prot, void **object);
void *fs_memfd_page(void *object, size_t index);
void fs_memfd_retain(void *object);
void fs_memfd_release(void *object);

/*
 * Open a special device file or a regular backend file.  User paths may be
 * absolute or app-relative; the filesystem layer normalises regular backend
 * paths to absolute Navy names.  Flags currently matter mainly for
 * truncate-on-open save-file handling.
 */
int fs_open(const char *pathname, int flags, int mode);

/* Read from the descriptor's current offset and advance that offset on success. */
size_t fs_read(int fd, void *buf, size_t len);

/* Regular and memory files advance by the accepted count. Special devices
 * such as /dev/framebuffer retain the offset set by fs_lseek(). */
size_t fs_write(int fd, const void *buf, size_t len);

/*
 * Reposition a descriptor using SEEK_SET, SEEK_CUR, or SEEK_END.  Regular files
 * delegate bound checks to the selected backend; special files use their table
 * size, for example the framebuffer byte length.
 */
size_t fs_lseek(int fd, size_t offset, int whence);

/* Release this process's descriptor and its shared open-description reference. */
int fs_close(int fd);

/* Fill project-owned syscall metadata for a pathname. */
int fs_stat(const char *pathname, NanosStat *buf);

/* Fill project-owned syscall metadata for an open descriptor. */
int fs_fstat(int fd, NanosStat *buf);

/* Return fixed-size NanosDirent syscall records for an open directory. */
int fs_getdents(int fd, void *buf, int len);

/* Resize an open regular file. */
int fs_ftruncate(int fd, size_t size);

/* Resize a regular file by pathname. */
int fs_truncate(const char *pathname, size_t size);

/* Remove a regular file. */
int fs_unlink(const char *pathname);

/* Create a directory. */
int fs_mkdir(const char *pathname, int mode);

/* Remove an empty directory. */
int fs_rmdir(const char *pathname);

/* Rename a file or supported directory entry. */
int fs_rename(const char *old_path, const char *new_path);
