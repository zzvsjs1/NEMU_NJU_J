#include "sc55/navy_sc55.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/sc55.h>
#include <unistd.h>

static int synth_fd = -1;
static int output_rate;

void navy_sc55_close(void)
{
    if (synth_fd >= 0)
    {
        close(synth_fd);
        synth_fd = -1;
    }
}

int navy_sc55_open(int sample_rate)
{
    if (sample_rate <= 0)
        return 0;

    if (synth_fd >= 0 && output_rate == sample_rate)
        return 1;

    navy_sc55_close();
    synth_fd = open("/dev/sc55", O_RDWR | O_CLOEXEC);
    if (synth_fd < 0)
    {
        perror("Doom music: opening /dev/sc55");
        return 0;
    }

    /* Set the clock once. All writes carry MIDI, and each read advances the
     * synthesiser by the requested number of PCM frames. */
    uint32_t rate = (uint32_t)sample_rate;
    if (ioctl(synth_fd, SC55_SET_SAMPLE_RATE, &rate) < 0)
    {
        fprintf(stderr, "Doom music: NEMU could not start the SC-55 at %d Hz\n", sample_rate);
        navy_sc55_close();
        return 0;
    }

    output_rate = sample_rate;
    return 1;
}

void navy_sc55_midi(const unsigned char *bytes, int len)
{
    if (synth_fd >= 0 && bytes && len > 0 && write(synth_fd, bytes, (size_t)len) != len)
    {
        /* A partial MIDI message leaves the synth out of sync with the score. */
        fprintf(stderr, "Doom music: SC-55 MIDI write failed\n");
        navy_sc55_close();
    }
}

void navy_sc55_render(short *stereo, int frames)
{
    if (!stereo || frames <= 0)
        return;

    size_t bytes = (size_t)frames * 2 * sizeof(*stereo);
    if (synth_fd >= 0)
    {
        if (read(synth_fd, stereo, bytes) == (ssize_t)bytes)
            return;

        fprintf(stderr, "Doom music: SC-55 PCM read failed\n");
        navy_sc55_close();
    }

    /* The mixer can still add sound effects to a silent music block. */
    memset(stereo, 0, bytes);
}
