#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/sc55.h>
#include <unistd.h>

/* Use active-sensing messages to exercise the MIDI stream without notes. */
static const uint8_t messages[] = {0xfe, 0xfe, 0xfe, 0xfe};
static int16_t samples[1025][2];

int main(void)
{
    uint32_t rate = 44100;
    assert(open("/dev/sc55", O_RDONLY) == -1 && errno == EINVAL);
    assert(open("/dev/sc55", O_WRONLY) == -1 && errno == EINVAL);
    int fd = open("/dev/sc55", O_RDWR | O_CLOEXEC);
    assert(fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC);
    assert(open("/dev/sc55", O_RDWR) == -1 && errno == EBUSY);

    /* The old first-write protocol must never configure the device. */
    assert(write(fd, &rate, sizeof(rate)) == -1 && errno == EINVAL);
    assert(read(fd, samples, sizeof(samples[0])) == -1 && errno == EINVAL);
    assert(write(fd, messages, 0) == 0 && read(fd, samples, 0) == 0);
    assert(ioctl(fd, 0) == -1 && errno == ENOTTY);
    assert(ioctl(fd, SC55_SET_SAMPLE_RATE, (uint32_t *)NULL) == -1 && errno == EFAULT);
    uint32_t pending;
    assert(ioctl(fd, SC55_GET_PENDING, &pending) == -1 && errno == EINVAL);
    assert(ioctl(fd, SC55_GET_PENDING, (uint32_t *)NULL) == -1 && errno == EFAULT);

    uint32_t invalid[] = {0, 7999, UINT32_MAX};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
    {
        assert(ioctl(fd, SC55_SET_SAMPLE_RATE, &invalid[i]) == -1 && errno == EINVAL);
    }

    int copy = dup(fd);
    assert(copy >= 0);
    if (ioctl(fd, SC55_SET_SAMPLE_RATE, &rate) < 0)
    {
        /* NEMU exposes the controller even without the optional synthesiser. */
        assert(errno == EIO);
        assert(write(copy, messages, sizeof(messages)) == -1 && errno == EINVAL);
        assert(close(fd) == 0 && close(copy) == 0);
        fd = open("/dev/sc55", O_RDWR);
        assert(fd >= 0 && close(fd) == 0);
        puts("SC55_TEST: backend unavailable, error handling passed");
        return 0;
    }

    assert(close(fd) == 0);
    assert(ioctl(fd, SC55_SET_SAMPLE_RATE, &rate) == -1 && errno == EBADF);
    assert(open("/dev/sc55", O_RDWR) == -1 && errno == EBUSY);
    assert(ioctl(copy, SC55_SET_SAMPLE_RATE, &rate) == -1 && errno == EBUSY);
    assert(ioctl(copy, SC55_GET_PENDING, &pending) == 0 && pending == 0);
    assert(write(copy, messages, sizeof(messages)) == sizeof(messages));
    assert(ioctl(copy, SC55_GET_PENDING, &pending) == 0 && pending == sizeof(messages));
    assert(read(copy, samples, 2) == -1 && errno == EINVAL);
    assert(ioctl(copy, SC55_GET_PENDING, &pending) == 0 && pending == sizeof(messages));
    assert(read(copy, samples, sizeof(samples)) == sizeof(samples));
    assert(ioctl(copy, SC55_GET_PENDING, &pending) == 0 && pending == 0);
    assert(close(copy) == 0);

    /* The final close releases the synth. A fresh session needs its own rate. */
    fd = open("/dev/sc55", O_RDWR);
    assert(fd >= 0);
    assert(write(fd, messages, sizeof(messages)) == -1 && errno == EINVAL);
    rate = 22050;
    assert(ioctl(fd, SC55_SET_SAMPLE_RATE, &rate) == 0);
    assert(close(fd) == 0);
    puts("SC55_TEST: PASS");
    return 0;
}
