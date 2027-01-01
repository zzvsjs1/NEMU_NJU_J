#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Exercise the real descriptor/IPC implementation without AM hardware or libc.
#define PGSIZE 4096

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

#include <poll.h>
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

static int serial_events;

int device_serial_events(void)
{
    return serial_events;
}

/** @brief Model one queued byte, followed by the configured error, hangup or empty-stream result. */
size_t serial_read(void *buffer, size_t offset, size_t length)
{
    assert(offset == 0);
    if (!length)
        return 0;

    if (serial_events & POLLIN)
    {
        *(char *)buffer = 'x';
        serial_events &= ~POLLIN;
        return 1;
    }

    if (serial_events & POLLERR)
        return (size_t)-FS_EIO;

    return serial_events & POLLHUP ? 0 : (size_t)-FS_EAGAIN;
}

size_t serial_write(const void *buffer, size_t offset, size_t length)
{
    (void)buffer;
    (void)offset;
    return length;
}

size_t keyboard_read(void *buffer, size_t offset, size_t length)
{
    assert(offset == 0 && length >= 5);
    memcpy(buffer, "kd A\n", 5);
    return 5;
}

size_t mouse_read(void *buffer, size_t offset, size_t length)
{
    assert(offset == 0 && length >= 9);
    memcpy(buffer, "mm 1 2 0\n", 9);
    return 9;
}

size_t framebuffer_size(void)
{
    return 640 * 480 * sizeof(uint32_t);
}

size_t framebuffer_write(const void *buffer, size_t offset, size_t length)
{
    return serial_write(buffer, offset, length);
}

int framebuffer_ioctl(unsigned long request, void *argument)
{
    (void)request;
    (void)argument;
    return -FS_ENOTTY;
}

int audio_acquire(int flags)
{
    return (flags & FS_O_ACCMODE) == FS_O_RDWR ? 0 : -FS_EINVAL;
}

void audio_release(void)
{
}

bool device_input_pending(int display, bool mouse)
{
    return display == 0 && !mouse;
}

bool device_audio_writable(int group)
{
    return group == 0;
}

size_t audio_write(const void *buffer, size_t offset, size_t length)
{
    return serial_write(buffer, offset, length);
}

int audio_ioctl(unsigned long request, void *argument)
{
    (void)request;
    (void)argument;
    return -FS_ENOTTY;
}

size_t audio_read(void *buffer, size_t offset, size_t length)
{
    (void)buffer;
    (void)offset;
    (void)length;
    return 0;
}

/** @brief Check shared UART input, per-open access flags and redirection of standard input. */
static void test_serial_device(void)
{
    int fd = fs_open("/dev/serial", FS_O_WRONLY | FS_O_CLOEXEC, 0);
    assert(fd > 2);
    int input = fs_open("/dev/serial", FS_O_RDONLY | FS_O_NONBLOCK, 0);
    int console = fs_open("/dev/serial", FS_O_RDWR, 0);
    assert(input > 2 && console > 2);

    NanosStat serial, standard_error;
    assert(fs_stat("/dev/serial", &serial) == 0 && serial.mode == (NANOS_S_IFCHR | 0666u));
    assert(fs_fstat(2, &standard_error) == 0 && serial.ino != standard_error.ino);
    assert(fs_fstat(fd, &serial) == 0 && serial.mode == (NANOS_S_IFCHR | 0666u));
    assert(fs_fcntl(fd, 1, 0) == FS_FD_CLOEXEC);
    assert(fs_read(fd, &serial, 1) == (size_t)-FS_EBADF);
    assert(fs_write(input, "x", 1) == (size_t)-FS_EBADF);
    assert(fs_write(0, "x", 1) == (size_t)-FS_EBADF);
    assert(fs_write(fd, "test", 4) == 4);
    assert(fs_write(console, "y", 1) == 1);
    assert(fs_read(console, NULL, 0) == 0 && fs_write(console, NULL, 0) == 0);
    assert(fs_read(console, NULL, 1) == (size_t)-FS_EFAULT);
    assert(fs_write(console, NULL, 1) == (size_t)-FS_EFAULT);

    char byte;
    assert(fs_is_nonblocking(input) && !fs_is_nonblocking(0));
    assert(fs_read(input, &byte, 1) == (size_t)-FS_EAGAIN);
    assert(fs_read(0, &byte, 1) == (size_t)-FS_EAGAIN && fs_would_block(0, false, 1));
    assert(fs_read(console, &byte, 1) == (size_t)-FS_EAGAIN && fs_would_block(console, false, 1));
    assert(!fs_would_block(console, true, 1));
    assert(fs_poll_events(&boot_files, 0, POLLIN | POLLOUT, 1, 0) == 0);
    assert(fs_poll_events(&boot_files, console, POLLIN | POLLOUT, 1, 0) == POLLOUT);

    // Stdin and every readable open observe one stream, regardless of display focus.
    serial_events = POLLIN;
    assert(fs_poll_events(&boot_files, 0, POLLIN, 1, 1) == POLLIN);
    assert(fs_poll_events(&boot_files, fd, POLLIN | POLLOUT, 1, 0) == POLLOUT);
    assert(fs_poll_events(&boot_files, input, POLLIN | POLLOUT, 1, 0) == POLLIN);
    assert(fs_poll_events(&boot_files, console, POLLIN | POLLOUT, 1, 0) == (POLLIN | POLLOUT));
    assert(fs_read(0, &byte, 1) == 1 && byte == 'x');
    assert(fs_poll_events(&boot_files, input, POLLIN, 1, 0) == 0);

    // Drain the final byte before a hangup becomes an EOF read.
    serial_events = POLLIN | POLLHUP;
    assert(fs_read(console, &byte, 1) == 1 && byte == 'x');
    assert(fs_poll_events(&boot_files, 0, POLLIN, 1, 0) == POLLHUP);
    assert(fs_poll_events(&boot_files, fd, POLLIN | POLLOUT, 1, 0) == POLLOUT);
    assert(fs_read(input, &byte, 1) == 0);
    serial_events = POLLERR;
    assert(fs_poll_events(&boot_files, console, POLLIN, 1, 0) == POLLERR);
    assert(fs_read(0, &byte, 1) == (size_t)-FS_EIO);

    // Redirecting descriptor zero must detach it from the UART.
    int saved = fs_dup(0);
    int pipe[2];
    assert(saved >= 0 && fs_pipe2(pipe, 0) == 0);
    assert(fs_dup2(pipe[0], 0) == 0);
    assert(fs_poll_events(&boot_files, 0, POLLIN, 1, 0) == 0);
    assert(fs_poll_events(&boot_files, saved, POLLIN, 1, 0) == POLLERR);
    assert(fs_write(pipe[1], "p", 1) == 1 && fs_read(0, &byte, 1) == 1 && byte == 'p');
    assert(fs_dup2(saved, 0) == 0 && fs_close(saved) == 0);
    assert(fs_close(pipe[0]) == 0 && fs_close(pipe[1]) == 0);
    serial_events = 0;

    assert(fs_ioctl(fd, 0, NULL) == -FS_ENOTTY);
    assert(fs_close(console) == 0);
    assert(fs_close(input) == 0);
    assert(fs_close(fd) == 0);
    assert(fs_write(1, "ok", 2) == 2 && fs_write(2, "ok", 2) == 2);
}

static void test_framebuffer_device(void)
{
    int fd = fs_open("/dev/framebuffer", FS_O_WRONLY | FS_O_CLOEXEC, 0);
    assert(fd >= 0);
    assert(fs_open("/dev/fb", FS_O_WRONLY, 0) < 0);
    assert(fs_open("/proc/dispinfo", FS_O_RDONLY, 0) < 0);
    assert(fs_open("/dev/framebuffer", FS_O_RDONLY, 0) == -FS_EACCES);
    assert(fs_open("/dev/framebuffer", FS_O_RDWR, 0) == -FS_EACCES);

    NanosStat info;
    assert(fs_stat("/dev/framebuffer", &info) == 0 && info.ino == 4);
    assert(info.mode == (NANOS_S_IFCHR | 0222u));
    assert(fs_fstat(fd, &info) == 0 && info.size == (int64_t)framebuffer_size());
    assert(fs_lseek(fd, 0, SEEK_END) == framebuffer_size());
    assert(fs_lseek(fd, 1, SEEK_CUR) == (size_t)-FS_EINVAL);
    assert(fs_lseek(fd, 0, SEEK_CUR) == framebuffer_size());
    assert(fs_ioctl(fd, 0, NULL) == -FS_ENOTTY);

    int other = fs_open("dev/framebuffer", FS_O_WRONLY, 0);
    assert(other >= 0 && fs_lseek(other, 0, SEEK_CUR) == 0);
    assert(fs_close(other) == 0);
    assert(fs_close(fd) == 0);
}

static void test_audio_device(void)
{
    int fd = fs_open("/dev/audio", FS_O_RDWR | FS_O_CLOEXEC, 0);
    assert(fd >= 0);
    assert(fs_open("/dev/sb", FS_O_WRONLY, 0) < 0);
    assert(fs_open("/dev/sbctl", FS_O_RDWR, 0) < 0);
    assert(fs_open("/dev/audio", FS_O_RDONLY, 0) == -FS_EINVAL);
    assert(fs_open("/dev/audio", FS_O_WRONLY, 0) == -FS_EINVAL);
    NanosStat audio, mouse;
    assert(fs_fstat(fd, &audio) == 0 && audio.mode == (NANOS_S_IFCHR | 0666u));
    assert(fs_stat("/dev/mouse", &mouse) == 0 && mouse.ino == 9);
    assert(fs_ioctl(1, 0, NULL) == -FS_ENOTTY);
    assert(fs_close(fd) == 0);
    assert(fs_ioctl(fd, 0, NULL) == -FS_EBADF);
}

static void test_input_devices(void)
{
    int keyboard = fs_open("/dev/keyboard", FS_O_RDONLY | FS_O_CLOEXEC, 0);
    int mouse = fs_open("/dev/mouse", FS_O_RDONLY | FS_O_CLOEXEC, 0);
    assert(keyboard >= 0 && mouse >= 0 && keyboard != mouse);
    assert(fs_open("/dev/events", FS_O_RDONLY, 0) < 0);
    assert(fs_open("/dev/keyboard", FS_O_WRONLY, 0) == -FS_EACCES);
    assert(fs_open("/dev/mouse", FS_O_RDWR, 0) == -FS_EACCES);

    NanosStat keyboard_stat, mouse_stat;
    assert(fs_stat("/dev/keyboard", &keyboard_stat) == 0);
    assert(fs_fstat(mouse, &mouse_stat) == 0);
    assert(keyboard_stat.mode == (NANOS_S_IFCHR | 0444u));
    assert(mouse_stat.mode == (NANOS_S_IFCHR | 0444u));
    assert(keyboard_stat.ino != mouse_stat.ino);

    char buffer[32];
    assert(fs_read(mouse, buffer, sizeof(buffer)) == 9 && memcmp(buffer, "mm 1 2 0\n", 9) == 0);
    assert(fs_read(keyboard, buffer, sizeof(buffer)) == 5 && memcmp(buffer, "kd A\n", 5) == 0);
    assert(fs_write(mouse, buffer, 1) == (size_t)-FS_EBADF);
    assert(fs_close(mouse) == 0);
    assert(fs_close(keyboard) == 0);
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

/** @brief Check atomic writes, descriptor sharing and readiness across close and reuse. */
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
    assert(fs_would_block(pipe[0], false, 1));
    assert(fs_is_nonblocking(pipe[0]));
    assert(fs_write(pipe[1], buffer, PGSIZE - 2) == PGSIZE - 2);
    assert(fs_write(pipe[1], "abc", 3) == (size_t)-FS_EAGAIN);
    assert(fs_would_block(pipe[1], true, 3));
    assert(!fs_would_block(pipe[1], true, 2));
    assert(fs_poll_events(&parent, pipe[0], POLLIN, 1, 0) == POLLIN);
    assert(fs_poll_events(&parent, pipe[1], POLLOUT, 3, 0) == 0);
    assert(fs_poll_events(&parent, pipe[1], POLLOUT, 2, 0) == POLLOUT);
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
    assert(!fs_would_block(pipe[0], false, 1));
    assert(fs_poll_events(&parent, pipe[0], POLLIN, 1, 0) & POLLHUP);
    const unsigned generation = parent.entries[pipe[0]].generation;
    assert(fs_close(pipe[0]) == 0);
    assert(fs_poll_events(&parent, pipe[0], POLLIN, 1, 0) == POLLNVAL);

    assert(fs_pipe2(pipe, 0) == 0);
    assert(!fs_is_nonblocking(pipe[0]));
    assert(parent.entries[pipe[0]].generation != generation);
    assert(fs_close(pipe[0]) == 0);
    assert(fs_write(pipe[1], "x", 1) == (size_t)-FS_EPIPE);
    assert(fs_close(pipe[1]) == 0);
    assert(fs_pipe2(pipe, 0x10) == -FS_EINVAL);
    fs_process_close_all(&parent);
    fs_process_switch(NULL);
}

/** @brief Exercise memory-file label limits, mapping references and allocation rollback. */
static void test_memory_files(void)
{
    FsProcess parent, child;
    assert(fs_process_init(&parent) == 0);
    fs_process_switch(&parent);

    // Move only the terminator to distinguish an overlong label from an exact fit.
    char label[FS_MEMFD_NAME_MAX + 2];
    memset(label, 'a', sizeof(label));
    label[sizeof(label) - 1] = '\0';
    assert(fs_memfd_create(label, 0) == -FS_EINVAL);
    label[FS_MEMFD_NAME_MAX] = '\0';
    int labelled_fd = fs_memfd_create(label, 0);
    assert(labelled_fd >= 0 && fs_close(labelled_fd) == 0);

    int fd = fs_memfd_create("framebuffer", 0);
    assert(fd == 3);
    assert(fs_ftruncate(fd, PGSIZE + 3) == 0);
    assert(live_pages == 3); // Two backing pages plus one pointer directory.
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

    // A partial allocation failure leaves the original file and pages intact.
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
    test_input_devices();
    test_serial_device();
    test_framebuffer_device();
    test_audio_device();
    test_process_descriptors();
    test_pipes();
    test_memory_files();
    fs_process_close_all(&boot_files);
    puts("Nanos descriptor, pipe and shared memory tests passed");
    return 0;
}
