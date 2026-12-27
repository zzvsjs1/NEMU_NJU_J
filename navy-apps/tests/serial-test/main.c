#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

int main(void)
{
    int fd = open("/dev/serial", O_WRONLY | O_CLOEXEC);
    assert(fd > STDERR_FILENO);
    assert(fcntl(fd, F_GETFD) == FD_CLOEXEC);
    assert((fcntl(fd, F_GETFL) & O_ACCMODE) == O_WRONLY);
    assert(open("/dev/serial", O_RDONLY) == -1 && errno == EACCES);
    assert(open("/dev/serial", O_RDWR) == -1 && errno == EACCES);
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

    /* The serial console must remain independent of application stderr. */
    int saved_error = dup(STDERR_FILENO);
    int capture[2];
    assert(saved_error >= 0 && pipe(capture) == 0);
    assert(dup2(capture[1], STDERR_FILENO) == STDERR_FILENO);
    assert(close(capture[1]) == 0);

    /* Joining these writes checks that both opens reach the same console. */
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
