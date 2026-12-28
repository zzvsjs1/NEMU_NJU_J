#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/sc55.h>
#include <sys/synth.h>
#include <unistd.h>

/* Use active-sensing messages to exercise the MIDI stream without notes. */
static const uint8_t messages[] = {0xfe, 0xfe, 0xfe, 0xfe};
static const uint8_t mute[] = {0xb0, 7, 0};
static const uint8_t note[] = {0xc0, 16, 0x90, 69, 100};
static int16_t samples[1025][2];

static int hear_note(int fd)
{
    /* Read up to eight blocks for serial delivery and the note attack.
     * Ignore low-level idle noise. Wall-clock time never drives the synth. */
    for (int block = 0; block < 8; block++)
    {
        assert(read(fd, samples, sizeof(samples)) == sizeof(samples));
        for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++)
        {
            for (int channel = 0; channel < 2; channel++)
            {
                int sample = samples[i][channel];
                if (sample > 128 || sample < -128)
                    return 1;
            }
        }
    }

    return 0;
}

static int test_dual_port(uint32_t model, uint32_t rate)
{
    assert(synth_model_rate(model) == rate);

    /* Reopen between ports so a previous note cannot mask a silent input. */
    for (uint32_t port = 0; port < 2; port++)
    {
        int fd = open(synth_model_path(model), O_RDWR);
        assert(fd >= 0);
        assert(ioctl(fd, SYNTH_SET_PORT, &port) == -1 && errno == EINVAL);
        uint32_t wrong_rate = rate == 32000 ? 44100 : 32000;
        assert(ioctl(fd, SYNTH_SET_SAMPLE_RATE, &wrong_rate) == -1 && errno == EINVAL);

        uint32_t pending;
        if (ioctl(fd, SYNTH_SET_SAMPLE_RATE, &rate) < 0)
        {
            assert(port == 0 && errno == EIO);
            assert(ioctl(fd, SYNTH_SET_PORT, &port) == -1 && errno == EINVAL);
            assert(ioctl(fd, SYNTH_GET_PENDING, &pending) == -1 && errno == EINVAL);
            assert(write(fd, note, sizeof(note)) == -1 && errno == EINVAL);
            assert(close(fd) == 0);
            return 0;
        }

        assert(ioctl(fd, SYNTH_GET_PENDING, &pending) == 0 && pending == 0);

        /* Mute channel 1 on the opposite input before sounding it here.
         * If A and B alias, this also silences the note under test. */
        uint32_t other = 1 - port;
        if (other != 0)
            assert(ioctl(fd, SYNTH_SET_PORT, &other) == 0);

        assert(write(fd, mute, sizeof(mute)) == sizeof(mute));
        assert(ioctl(fd, SYNTH_GET_PENDING, &pending) == 0 && pending == sizeof(mute));
        assert(ioctl(fd, SYNTH_SET_PORT, &port) == 0);
        assert(write(fd, messages, sizeof(messages)) == sizeof(messages));
        assert(ioctl(fd, SYNTH_GET_PENDING, &pending) == 0 && pending == sizeof(mute) + sizeof(messages));
        assert(read(fd, samples, sizeof(samples)) == sizeof(samples));
        assert(ioctl(fd, SYNTH_GET_PENDING, &pending) == 0 && pending == 0);

        uint32_t invalid_port = 2;
        assert(ioctl(fd, SYNTH_SET_PORT, &invalid_port) == -1 && errno == EINVAL);
        assert(write(fd, note, sizeof(note)) == sizeof(note));
        assert(hear_note(fd));
        assert(close(fd) == 0);
    }

    return 1;
}

static int test_sc55(void)
{
    /* Existing SC-55 callers keep using their original path and requests. */
    assert(synth_model_rate(SYNTH_MODEL_SC55) == 32000);
    uint32_t rate = 44100;
    int fd = open("/dev/sc55", O_RDWR | O_CLOEXEC);
    assert(fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC);
    assert(open("/dev/sc55", O_RDWR) == -1 && errno == EBUSY);

    /* The old first-write protocol must never configure the device. */
    assert(write(fd, &rate, sizeof(rate)) == -1 && errno == EINVAL);
    assert(read(fd, samples, sizeof(samples[0])) == -1 && errno == EINVAL);
    assert(write(fd, messages, 0) == 0 && read(fd, samples, 0) == 0);
    assert(ioctl(fd, 0) == -1 && errno == ENOTTY);
    assert(ioctl(fd, SYNTH_SET_PORT, (uint32_t *)NULL) == -1 && errno == EFAULT);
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
        return 0;
    }

    assert(close(fd) == 0);
    assert(ioctl(fd, SC55_SET_SAMPLE_RATE, &rate) == -1 && errno == EBADF);
    assert(open("/dev/sc55", O_RDWR) == -1 && errno == EBUSY);
    assert(ioctl(copy, SC55_SET_SAMPLE_RATE, &rate) == -1 && errno == EBUSY);
    uint32_t port = 1;
    assert(ioctl(copy, SYNTH_SET_PORT, &port) == -1 && errno == EINVAL);
    port = 0;
    assert(ioctl(copy, SYNTH_SET_PORT, &port) == 0);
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
    return 1;
}

static void test_independent_devices(const int available[SYNTH_MODEL_COUNT])
{
    int fds[SYNTH_MODEL_COUNT];

    for (uint32_t model = 0; model < SYNTH_MODEL_COUNT; model++)
    {
        const char *path = synth_model_path(model);
        assert(open(path, O_RDONLY) == -1 && errno == EINVAL);
        assert(open(path, O_WRONLY) == -1 && errno == EINVAL);
        int fd = open(path, O_RDWR);
        assert(fd >= 0);
        assert(open(path, O_RDWR) == -1 && errno == EBUSY);

        /* The retired model-selection request cannot redirect this node. */
        assert(ioctl(fd, NAVY_IOCTL_WRITE(6, uint32_t), &model) == -1 && errno == ENOTTY);
        fds[model] = dup(fd);
        assert(fds[model] >= 0 && close(fd) == 0);
        assert(open(path, O_RDWR) == -1 && errno == EBUSY);

        uint32_t rate = synth_model_rate(model);
        if (!available[model])
        {
            assert(ioctl(fds[model], SYNTH_SET_SAMPLE_RATE, &rate) == -1 && errno == EIO);
            continue;
        }

        assert(ioctl(fds[model], SYNTH_SET_SAMPLE_RATE, &rate) == 0);
        if (model != SYNTH_MODEL_SC55)
        {
            /* Leave SC-88Pro on B and SD-90 on A. A shared port selector
             * would send the SC-88Pro note below to its muted input. */
            uint32_t port = model == SYNTH_MODEL_SC88PRO ? 1 : 0;
            uint32_t other = 1 - port;
            assert(ioctl(fds[model], SYNTH_SET_PORT, &other) == 0);
            assert(write(fds[model], mute, sizeof(mute)) == sizeof(mute));
            assert(ioctl(fds[model], SYNTH_SET_PORT, &port) == 0);
        }

        assert(write(fds[model], messages, model + 1) == (ssize_t)(model + 1));
    }

    /* Rendering and closing one model must leave every other queue intact. */
    for (uint32_t model = 0; model < SYNTH_MODEL_COUNT; model++)
    {
        uint32_t pending;
        if (available[model])
        {
            uint32_t expected = model + 1 + (model == SYNTH_MODEL_SC55 ? 0 : sizeof(mute));
            assert(ioctl(fds[model], SYNTH_GET_PENDING, &pending) == 0 && pending == expected);
            assert(read(fds[model], samples, sizeof(samples)) == sizeof(samples));
            assert(ioctl(fds[model], SYNTH_GET_PENDING, &pending) == 0 && pending == 0);
            if (model != SYNTH_MODEL_SC55)
            {
                assert(write(fds[model], note, sizeof(note)) == sizeof(note));
                assert(hear_note(fds[model]));
            }
        }

        assert(close(fds[model]) == 0);
        int fd = open(synth_model_path(model), O_RDWR);
        assert(fd >= 0);
        assert(ioctl(fd, SYNTH_GET_PENDING, &pending) == -1 && errno == EINVAL);
        assert(close(fd) == 0);
    }
}

int main(void)
{
    assert(strcmp(synth_model_path(SYNTH_MODEL_SC55), "/dev/sc55") == 0);
    assert(strcmp(synth_model_path(SYNTH_MODEL_SC88PRO), "/dev/sc88pro") == 0);
    assert(strcmp(synth_model_path(SYNTH_MODEL_SD90), "/dev/sd90") == 0);
    assert(synth_model_path(SYNTH_MODEL_COUNT) == NULL);
    assert(synth_model_rate(SYNTH_MODEL_COUNT) == 0);

    int available[SYNTH_MODEL_COUNT];
    available[SYNTH_MODEL_SC88PRO] = test_dual_port(SYNTH_MODEL_SC88PRO, 32000);
    available[SYNTH_MODEL_SD90] = test_dual_port(SYNTH_MODEL_SD90, 44100);
    available[SYNTH_MODEL_SC55] = test_sc55();
    test_independent_devices(available);

    puts(available[SYNTH_MODEL_SC88PRO] ? "SC88PRO_TEST: PASS" : "SC88PRO_TEST: backend unavailable, error handling passed");
    puts(available[SYNTH_MODEL_SD90] ? "SD90_TEST: PASS" : "SD90_TEST: backend unavailable, error handling passed");
    puts(available[SYNTH_MODEL_SC55] ? "SC55_TEST: PASS" : "SC55_TEST: backend unavailable, error handling passed");
    return 0;
}
