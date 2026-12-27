#include "pcm.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void pcm_close(PcmStream *stream)
{
    if (stream)
    {
        if (stream->format == MUSIC_FLAC)
        {
            flac_close(stream->flac);
        }

        close(stream->fd);
        free(stream);
    }
}

const char *pcm_open(PcmStream **out, const char *path, MusicFormat format)
{
    PcmStream *s = calloc(1, sizeof(*s));

    if (!s)
    {
        return "Not enough memory for audio";
    }

    s->format = format;
    s->fd = open(path, O_RDONLY | O_CLOEXEC);

    if (s->fd < 0)
    {
        free(s);
        return "Cannot open audio file";
    }

    struct stat info;

    if (fstat(s->fd, &info) < 0 || !S_ISREG(info.st_mode) || info.st_size <= 0)
    {
        pcm_close(s);
        return "Invalid or empty audio file";
    }

    s->bytes = info.st_size;
    const char *error = format == MUSIC_FLAC ? flac_open(s) : wav_open(s);

    if (error)
    {
        pcm_close(s);
        return error;
    }

    *out = s;
    return NULL;
}

static bool refill(PcmStream *s, uint64_t index)
{
    /* Interpolation can straddle a window. Preserve the left endpoint
     * instead of making a compressed decoder seek backwards by one frame. */
    unsigned keep = s->count && index == s->first + s->count - 1;

    if (keep)
    {
        s->samples[0] = s->samples[2 * s->count - 2];
        s->samples[1] = s->samples[2 * s->count - 1];
    }

    unsigned count = PCM_WINDOW;

    if (s->frames - index < count)
    {
        count = (unsigned)(s->frames - index);
    }

    s->count = 0;
    int16_t *dst = s->samples + 2 * keep;
    bool ok = s->format == MUSIC_FLAC ? flac_read(s, index + keep, dst, count - keep) : wav_read(s, index + keep, dst, count - keep);

    if (!ok)
    {
        return false;
    }

    s->first = index;
    s->count = count;
    return true;
}

int pcm_render(PcmStream *s, uint64_t position, int speed, int16_t *pcm, int capacity)
{
    int frames = 0;

    while (frames < capacity && position < s->frames * 100)
    {
        uint64_t index = position / 100;
        unsigned fraction = position % 100;
        bool interpolate = fraction && index + 1 < s->frames;

        if (index < s->first || index - s->first + interpolate >= s->count)
        {
            if (!refill(s, index))
            {
                return -1;
            }
        }

        unsigned offset = (unsigned)(index - s->first);
        const int16_t *src = s->samples + 2 * offset;

        if (speed == 100 && !fraction)
        {
            int n = (int)(s->count - offset);

            if (n > capacity - frames)
            {
                n = capacity - frames;
            }

            memcpy(pcm + 2 * frames, src, 2 * n * sizeof(*pcm));
            frames += n;
            position += n * 100;
            continue;
        }

        for (int ch = 0; ch < 2; ++ch)
        {
            int value = src[ch];

            if (interpolate)
            {
                value += (src[ch + 2] - value) * (int)fraction / 100;
            }

            pcm[2 * frames + ch] = (int16_t)value;
        }

        ++frames;
        position += speed;
    }

    return frames;
}
