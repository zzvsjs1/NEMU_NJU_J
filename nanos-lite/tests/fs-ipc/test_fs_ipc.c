#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Exercise the real descriptor/IPC implementation without AM hardware or libc. */
#define __COMMON_H__
#define __MEMORY_H__
#define PGSIZE 4096

typedef struct
{
    bool present;
    size_t vmemsz;
} AM_GPU_CONFIG_T;

#define io_read(reg) ((AM_GPU_CONFIG_T){.present = true, .vmemsz = 640 * 480 * 4})

static size_t live_pages;
static int allocation_budget = -1;

void *new_page(size_t count)
{
    assert(count == 1);

    if (allocation_budget == 0)
    {
        return NULL;
    }

    if (allocation_budget > 0)
    {
        allocation_budget--;
    }

    void *page = aligned_alloc(PGSIZE, PGSIZE);
    assert(page != NULL);
    memset(page, 0xa5, PGSIZE);
    live_pages++;
    return page;
}

void free_page(void *page)
{
    assert(page != NULL && live_pages != 0);
    live_pages--;
    free(page);
}

#include "../../src/fs.c"
#include "../../src/fs_ipc.c"

static unsigned backend_closes;
static char regular_bytes[64] = "abcdef";

static int backend_init(void)
{
    return 0;
}

static int backend_open(const char *path, FsFile *file)
{
    if (strcmp(path, "/file") != 0)
    {
        return -1;
    }

    memset(file, 0, sizeof(*file));
    file->size = 6;
    return 0;
}

static int backend_lookup(const char *path, FsMetadata *metadata)
{
    if (strcmp(path, "/file") != 0)
    {
        return -1;
    }

    *metadata = (FsMetadata){.size = 6, .inode = 1};
    return 0;
}

static size_t backend_read(FsFile *file, size_t offset, void *buffer, size_t length)
{
    if (offset >= file->size)
    {
        return 0;
    }

    if (length > file->size - offset)
    {
        length = file->size - offset;
    }

    memcpy(buffer, regular_bytes + offset, length);
    return length;
}

static size_t backend_write(FsFile *file, size_t offset, const void *buffer, size_t length)
{
    if (offset > sizeof(regular_bytes) || length > sizeof(regular_bytes) - offset)
    {
        return (size_t)-1;
    }

    memcpy(regular_bytes + offset, buffer, length);

    if (file->size < offset + length)
    {
        file->size = offset + length;
    }

    return length;
}

static size_t backend_seek(FsFile *file, size_t current, size_t offset, int whence)
{
    return seek_offset(current, file->size, offset, whence);
}

static int backend_close(FsFile *file)
{
    (void)file;
    backend_closes++;
    return 0;
}

const FsBackend regular_fs_backend = {
    .init = backend_init,
    .open = backend_open,
    .lookup = backend_lookup,
    .read = backend_read,
    .write = backend_write,
    .lseek = backend_seek,
    .close = backend_close,
};

size_t serial_write(const void *buffer, size_t offset, size_t length)
{
    (void)buffer;
    (void)offset;
    return length;
}

size_t events_read(void *buffer, size_t offset, size_t length)
{
    (void)buffer;
    (void)offset;
    (void)length;
    return 0;
}

size_t dispinfo_read(void *buffer, size_t offset, size_t length)
{
    return events_read(buffer, offset, length);
}

size_t fb_write(const void *buffer, size_t offset, size_t length)
{
    return serial_write(buffer, offset, length);
}

size_t sb_write(const void *buffer, size_t offset, size_t length)
{
    return serial_write(buffer, offset, length);
}

size_t sbctl_write(const void *buffer, size_t offset, size_t length)
{
    return serial_write(buffer, offset, length);
}

size_t sbctl_read(void *buffer, size_t offset, size_t length)
{
    return events_read(buffer, offset, length);
}

static void test_process_descriptors(void)
{
    FsProcess parent, child;
    assert(fs_process_init(&parent) == 0);
    fs_process_switch(&parent);

    int fd = fs_open("/file", FS_O_RDONLY, 0);
    assert(fd == 3);
    int duplicate = fs_dup(fd);
    assert(duplicate == 4);
    char buffer[8] = {0};
    assert(fs_read(fd, buffer, 1) == 1 && buffer[0] == 'a');
    assert(fs_read(duplicate, buffer, 1) == 1 && buffer[0] == 'b');

    fs_process_clone(&child, &parent);
    fs_process_switch(&child);
    assert(fs_close(fd) == 0);
    assert(fs_read(duplicate, buffer, 1) == 1 && buffer[0] == 'c');
    assert(fs_fcntl(duplicate, 2, FS_FD_CLOEXEC) == 0);
    fs_process_exec(&child);
    assert(fs_read(duplicate, buffer, 1) == (size_t)-FS_EBADF);
    fs_process_close_all(&child);

    fs_process_switch(&parent);
    assert(fs_fcntl(duplicate, 1, 0) == 0);
    assert(fs_read(fd, buffer, 1) == 1 && buffer[0] == 'd');
    assert(backend_closes == 0);
    assert(fs_dup2(fd, duplicate) == duplicate);
    assert(fs_close(fd) == 0);
    assert(backend_closes == 0);
    assert(fs_close(duplicate) == 0);
    assert(backend_closes == 1);
    assert(fs_close(duplicate) == -FS_EBADF);
    fs_process_close_all(&parent);
    fs_process_switch(NULL);
}

static void test_pipes(void)
{
    FsProcess parent, child;
    assert(fs_process_init(&parent) == 0);
    fs_process_switch(&parent);
    int pipe[2];
    assert(fs_pipe2(pipe, FS_O_NONBLOCK) == 0);
    assert(pipe[0] == 3 && pipe[1] == 4);
    char buffer[PGSIZE];
    memset(buffer, 'p', sizeof(buffer));
    assert(fs_read(pipe[0], buffer, 1) == (size_t)-FS_EAGAIN);
    assert(fs_would_block(pipe[0], false));
    assert(fs_is_nonblocking(pipe[0]));
    assert(fs_write(pipe[1], buffer, PGSIZE - 2) == PGSIZE - 2);
    assert(fs_write(pipe[1], "abc", 3) == (size_t)-FS_EAGAIN);
    assert(fs_would_block(pipe[1], true));
    assert(fs_read(pipe[0], buffer, PGSIZE - 2) == PGSIZE - 2);
    assert(fs_write(pipe[1], "hello", 5) == 5);

    fs_process_clone(&child, &parent);
    assert(fs_close(pipe[1]) == 0);
    fs_process_switch(&child);
    assert(fs_close(pipe[0]) == 0);
    assert(fs_dup2(pipe[1], 1) == 1);
    assert(fs_close(pipe[1]) == 0);
    assert(fs_write(1, "!", 1) == 1);
    fs_process_close_all(&child);

    fs_process_switch(&parent);
    memset(buffer, 0, sizeof(buffer));
    assert(fs_read(pipe[0], buffer, 6) == 6);
    assert(memcmp(buffer, "hello!", 6) == 0);
    assert(fs_read(pipe[0], buffer, 1) == 0);
    assert(!fs_would_block(pipe[0], false));
    assert(fs_close(pipe[0]) == 0);

    assert(fs_pipe2(pipe, 0) == 0);
    assert(!fs_is_nonblocking(pipe[0]));
    assert(fs_close(pipe[0]) == 0);
    assert(fs_write(pipe[1], "x", 1) == (size_t)-FS_EPIPE);
    assert(fs_close(pipe[1]) == 0);
    assert(fs_pipe2(pipe, 0x10) == -FS_EINVAL);
    fs_process_close_all(&parent);
    fs_process_switch(NULL);
}

static void test_memory_files(void)
{
    FsProcess parent, child;
    assert(fs_process_init(&parent) == 0);
    fs_process_switch(&parent);
    int fd = fs_memfd_create("framebuffer", 0);
    assert(fd == 3);
    assert(fs_ftruncate(fd, PGSIZE + 3) == 0);
    assert(live_pages == 3); /* Two backing pages plus one pointer directory. */
    assert(fs_lseek(fd, PGSIZE - 2, SEEK_SET) == PGSIZE - 2);
    assert(fs_write(fd, "hello", 5) == 5);
    void *mapping;
    assert(fs_memfd_acquire(fd, 0, PGSIZE + 3, 3, &mapping) == 0);
    uint8_t *first = fs_memfd_page(mapping, 0);
    uint8_t *second = fs_memfd_page(mapping, 1);
    assert(first[0] == 0 && first[PGSIZE - 2] == 'h' && second[0] == 'l');
    assert(fs_ftruncate(fd, 1) == -FS_EBUSY);

    fs_process_clone(&child, &parent);
    fs_process_switch(&child);
    void *child_mapping;
    assert(fs_memfd_acquire(fd, 0, PGSIZE + 3, 3, &child_mapping) == 0);
    assert(child_mapping == mapping);
    assert(fs_memfd_page(child_mapping, 0) == first);
    first[123] = 42;
    assert(((uint8_t *)fs_memfd_page(child_mapping, 0))[123] == 42);
    fs_process_close_all(&child);
    fs_memfd_release(child_mapping);

    fs_process_switch(&parent);
    assert(fs_close(fd) == 0);
    assert(live_pages == 3);
    assert(first[123] == 42);
    fs_memfd_release(mapping);
    assert(live_pages == 0);

    fd = fs_memfd_create("resize", 1);
    assert(fs_ftruncate(fd, 10) == 0);
    assert(fs_write(fd, "abcdefghij", 10) == 10);
    assert(fs_ftruncate(fd, 3) == 0);
    assert(fs_ftruncate(fd, 10) == 0);
    assert(fs_lseek(fd, 0, SEEK_SET) == 0);
    char buffer[10];
    assert(fs_read(fd, buffer, sizeof(buffer)) == sizeof(buffer));
    assert(memcmp(buffer, "abc\0\0\0\0\0\0\0", 10) == 0);

    /* A partial allocation failure leaves the original file and pages intact. */
    allocation_budget = 1;
    assert(fs_ftruncate(fd, 4 * PGSIZE) == -FS_ENOMEM);
    allocation_budget = -1;
    assert(live_pages == 2);
    NanosStat metadata;
    assert(fs_fstat(fd, &metadata) == 0 && metadata.size == 10);
    fs_process_exec(&parent);
    assert(fs_fstat(fd, &metadata) == -FS_EBADF);
    assert(live_pages == 0);
    fs_process_close_all(&parent);
    fs_process_switch(NULL);
}

int main(void)
{
    init_fs();
    test_process_descriptors();
    test_pipes();
    test_memory_files();
    fs_process_close_all(&boot_files);
    puts("Nanos descriptor, pipe and shared memory tests passed");
    return 0;
}
