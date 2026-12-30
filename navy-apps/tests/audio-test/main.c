#define _GNU_SOURCE
#include <NDL.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/audio.h>
#include <sys/ioctl.h>
#include <sys/synth.h>
#include <sys/wait.h>
#include <unistd.h>

/* Three stereo frames have exactly the same byte length as AudioConfig. */
static int16_t frames[6];
static uint8_t silence[NAVY_AUDIO_BUFSIZE + 4];

static int32_t free_bytes(int fd)
{
    int32_t space = -1;
    assert(read(fd, &space, sizeof(space)) == sizeof(space));
    return space;
}

#ifndef __ISA_NATIVE__
static void check_inherited_stream(void)
{
    int gate[2];
    assert(pipe(gate) == 0);
    int fd = open("/dev/audio", O_RDWR);
    assert(fd >= 0);
    struct pollfd watch = {.fd = fd, .events = POLLOUT};
    assert(poll(&watch, 1, 0) == 0);
    AudioConfig config = {22050, 1, 256};
    assert(ioctl(fd, AUDIO_SET_CONFIG, &config) == 0);
    assert(poll(&watch, 1, 0) == 1 && watch.revents == POLLOUT);

    int alias = dup(fd);
    int other = open("/dev/audio", O_RDWR);
    assert(alias >= 0 && other >= 0 && close(fd) == 0);
    /* A synthesiser model still has one exclusive open description.
     * Opening it without setting a sample rate needs no host ROM files. */
    int synth = open(SYNTH_PATH_SC55, O_RDWR);
    assert(synth >= 0 && open(SYNTH_PATH_SC55, O_RDWR) == -1 && errno == EBUSY);
    pid_t child = fork();
    assert(child >= 0);

    if (child == 0)
    {
        char token;
        assert(close(gate[1]) == 0);
        assert(read(gate[0], &token, 1) == 1 && token == 'G');
        assert(open(SYNTH_PATH_SC55, O_RDWR) == -1 && errno == EBUSY);
        assert(write(alias, frames, sizeof(frames)) == sizeof(frames));
        assert(close(alias) == 0);

        /* Even a separate open description in the same group shares the
         * configured stream. Leave its final release to process teardown. */
        assert(write(other, frames, sizeof(frames)) == sizeof(frames));
        _exit(0);
    }

    assert(close(alias) == 0 && close(other) == 0 && close(synth) == 0);
    assert(close(gate[0]) == 0 && write(gate[1], "G", 1) == 1 && close(gate[1]) == 0);
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    synth = open(SYNTH_PATH_SC55, O_RDWR);
    assert(synth >= 0 && close(synth) == 0);
    fd = open("/dev/audio", O_RDWR);
    assert(fd >= 0 && write(fd, frames, sizeof(frames)) == -1 && errno == EINVAL);
    assert(close(fd) == 0);
}
#endif

static void check_device(void)
{
    int fd = open("/dev/audio", O_RDWR | O_CLOEXEC);
    assert(fd >= 0);
    assert(fcntl(fd, F_GETFD) == FD_CLOEXEC);
    assert(open("/dev/sb", O_WRONLY) == -1);
    assert(open("/dev/sbctl", O_RDWR) == -1);
    assert(open("/dev/audio", O_RDONLY) == -1 && errno == EINVAL);
    assert(open("/dev/audio", O_WRONLY) == -1 && errno == EINVAL);

    int second = open("/dev/audio", O_RDWR);
    assert(second >= 0 && second != fd);
    assert(close(second) == 0);

    int32_t capacity = free_bytes(fd);
    assert(capacity > 0);
#ifdef __ISA_NATIVE__
    assert(capacity == 65536);
#endif

    /* A query always starts at the first byte of the same binary record. */
    unsigned char bytes[8];
    memset(bytes, 0xa5, sizeof(bytes));
    assert(read(fd, bytes, 0) == 0 && bytes[0] == 0xa5);
    assert(read(fd, bytes, 2) == 2);
    assert(memcmp(bytes, &capacity, 2) == 0 && bytes[2] == 0xa5);
    assert(read(fd, bytes, sizeof(bytes)) == sizeof(capacity));
    assert(memcmp(bytes, &capacity, sizeof(capacity)) == 0 && bytes[4] == 0xa5);

    assert(write(fd, frames, 0) == 0);
    assert(write(fd, frames, sizeof(frames)) == -1 && errno == EINVAL);

    AudioConfig invalid[] = {{0, 2, 512}, {44100, 9, 512}, {44100, 2, 65536}};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
        assert(ioctl(fd, AUDIO_SET_CONFIG, &invalid[i]) == -1 && errno == EINVAL);

    AudioConfig cfg = {44100, 2, 512};
    assert(ioctl(-1, AUDIO_SET_CONFIG, &cfg) == -1 && errno == EBADF);
    assert(ioctl(fd, 0) == -1 && errno == ENOTTY);
    assert(ioctl(fd, AUDIO_SET_CONFIG, (AudioConfig *)NULL) == -1 && errno == EFAULT);
    assert(ioctl(fd, AUDIO_SET_CONFIG, &cfg) == 0);
    assert(free_bytes(fd) == capacity);

    int other = dup(fd);
    assert(other >= 0);
    assert(close(fd) == 0);
    assert(write(other, frames, sizeof(frames)) == sizeof(frames));
    size_t submitted = 0;
    while (submitted < sizeof(silence))
    {
        ssize_t count = write(other, silence + submitted, sizeof(silence) - submitted);
        assert(count > 0 && (size_t)count <= sizeof(silence) - submitted);
#ifndef __ISA_NATIVE__
        /* Each NEMU submission is bounded, including on the dummy backend
         * where the device drains immediately after every append. */
        assert(count <= capacity);
#endif
        submitted += (size_t)count;
    }

    int32_t available = free_bytes(other);
    assert(available >= 0 && available <= capacity);

    /* Seeking restarts a stream with the same format. No samples from the
     * previous playback position may occupy the guest queue afterwards. */
    assert(ioctl(other, AUDIO_SET_CONFIG, &cfg) == 0);
    assert(free_bytes(other) == capacity);
    assert(write(other, frames, sizeof(frames)) == sizeof(frames));

    cfg.channels = 0;
    assert(ioctl(other, AUDIO_SET_CONFIG, &cfg) == -1 && errno == EINVAL);
    assert(write(other, frames, sizeof(frames)) == sizeof(frames));

    cfg = (AudioConfig){22050, 1, 256};
    assert(ioctl(other, AUDIO_SET_CONFIG, &cfg) == 0);
    assert(free_bytes(other) == capacity);
    assert(close(other) == 0);
}

static void check_non_audio_ioctl(void)
{
    int fds[2];
    assert(pipe(fds) == 0);
    AudioConfig cfg = {44100, 2, 512};
    assert(ioctl(fds[0], AUDIO_SET_CONFIG, &cfg) == -1 && errno == ENOTTY);
#ifdef __ISA_NATIVE__
    /* Navy's interposer must still pass ordinary host ioctls through. */
    int bytes = -1;
    assert(write(fds[1], frames, sizeof(frames)) == sizeof(frames));
    assert(ioctl(fds[0], FIONREAD, &bytes) == 0 && bytes == sizeof(frames));
#endif
    assert(close(fds[0]) == 0);
    assert(close(fds[1]) == 0);
}

static void check_ndl(void)
{
    int capacity = NDL_QueryAudio();
    assert(capacity > 0);
    NDL_OpenAudio(44100, 2, 512);
    assert(NDL_QueryAudio() == capacity);
    assert(NDL_PlayAudio(frames, sizeof(frames)) == sizeof(frames));
    NDL_OpenAudio(22050, 1, 256);
    assert(NDL_QueryAudio() == capacity);
    NDL_CloseAudio();
    NDL_OpenAudio(44100, 2, 512);
    assert(NDL_QueryAudio() == capacity);
    NDL_Quit();
    assert(NDL_QueryAudio() == capacity);
    NDL_CloseAudio();
}

int main(void)
{
    check_device();
#ifndef __ISA_NATIVE__
    check_inherited_stream();
#endif
    check_non_audio_ioctl();
    check_ndl();
    puts("AUDIO_TEST: PASS");
    return 0;
}
