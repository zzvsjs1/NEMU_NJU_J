#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

/**
 * @brief Check serial access modes and echo binary guest input until EOF.
 *
 * On Nanos, stdin and both serial opens share one receiver. Polling one
 * descriptor must leave the first byte available through another.
 */
static void test_input(void)
{
#ifdef __ISA_NATIVE__
    // Navy's Linux adapter still exposes a write-only console.
    assert(open("/dev/serial", O_RDONLY) == -1 && errno == EACCES);
    assert(open("/dev/serial", O_RDWR) == -1 && errno == EACCES);
#else
    int input = open("/dev/serial", O_RDONLY | O_NONBLOCK);
    int console = open("/dev/serial", O_RDWR);
    assert(input >= 0 && console >= 0);
    assert(write(input, "x", 1) == -1 && errno == EBADF);

    // Start one byte into a page so a full buffer spans three DMA pages.
    static char storage[8194] __attribute__((aligned(4096)));
    char *data = storage + 1;
    assert(read(console, data, 0) == 0);
    ssize_t n = read(input, data, 1);
    if (n < 0)
    {
        assert(errno == EAGAIN);
        // The interactive test waits for this unterminated prompt, then
        // sends one byte to stdin before exercising blocking device reads.
        assert(write(console, "uart> ", 6) == 6);
        struct pollfd port = {.fd = input, .events = POLLIN};
        assert(poll(&port, 1, -1) == 1 && (port.revents & (POLLIN | POLLHUP)));
        n = read(STDIN_FILENO, data, 1);
    }

    while (n > 0)
    {
        assert(write(console, data, n) == n);
        n = read(console, data, sizeof(storage) - 1);
    }

    assert(n == 0 && close(input) == 0 && close(console) == 0);
#endif
}

/** @brief Exercise serial descriptor flags, duplication and output after redirecting stderr. */
int main(void)
{
    int fd = open("/dev/serial", O_WRONLY | O_CLOEXEC);
    assert(fd > STDERR_FILENO);
    assert(fcntl(fd, F_GETFD) == FD_CLOEXEC);
    assert((fcntl(fd, F_GETFL) & O_ACCMODE) == O_WRONLY);
    test_input();
    assert(open("/dev/serial", O_WRONLY | O_DIRECTORY) == -1 && errno == ENOTDIR);

    char byte;
    assert(read(fd, &byte, 1) == -1 && errno == EBADF);
    assert(ioctl(fd, 0) == -1 && errno == ENOTTY);
    assert(lseek(fd, 1, SEEK_SET) == -1 && errno == EINVAL);
    assert(lseek(fd, 0, SEEK_CUR) == 0);
    assert(write(fd, "", 0) == 0);

#ifdef __ISA_NATIVE__
    struct winsize size;
    assert(ioctl(fd, TIOCGWINSZ, &size) == -1 && errno == ENOTTY);
#endif

    int other = open("/dev/serial", O_WRONLY);
    assert(other >= 0 && other != fd && fcntl(other, F_GETFD) == 0);
    int copy = dup(fd);
    assert(copy >= 0 && close(fd) == 0);
    assert(write(fd, "x", 1) == -1 && errno == EBADF);

    // Redirect stderr to a pipe. Its reader should see EOF with no serial data.
    int saved_error = dup(STDERR_FILENO);
    int capture[2];
    assert(saved_error >= 0 && pipe(capture) == 0);
    assert(dup2(capture[1], STDERR_FILENO) == STDERR_FILENO);
    assert(close(capture[1]) == 0);

    // Joining these writes checks that both opens reach the same console.
    const char prefix[] = "SERIAL_TEST: ";
    const char suffix[] = "output\n";
    ssize_t written = write(copy, prefix, sizeof(prefix) - 1);
    assert(dup2(saved_error, STDERR_FILENO) == STDERR_FILENO);
    assert(close(saved_error) == 0);
    assert(written == sizeof(prefix) - 1);
    assert(read(capture[0], &byte, 1) == 0);
    assert(close(capture[0]) == 0);
    assert(close(copy) == 0);
    assert(write(other, suffix, sizeof(suffix) - 1) == sizeof(suffix) - 1);
    assert(close(other) == 0);
    assert(write(STDERR_FILENO, "", 0) == 0);
    puts("SERIAL_TEST: PASS");
    return 0;
}
