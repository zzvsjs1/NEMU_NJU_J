#include "pcm.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>

static uint16_t le16(const uint8_t *b)
{
    return b[0] | (uint16_t)b[1] << 8;
}

static uint32_t le32(const uint8_t *b)
{
    return le16(b) | (uint32_t)le16(b + 2) << 16;
}

static bool read_at(int fd, off_t offset, uint8_t *dst, size_t size)
{
    if (lseek(fd, offset, SEEK_SET) != offset)
    {
        return false;
    }

    while (size)
    {
        ssize_t n = read(fd, dst, size);

        if (n < 0 && errno == EINTR)
        {
            continue;
        }

        if (n <= 0)
        {
            return false;
        }

        dst += n;
        size -= (size_t)n;
    }

    return true;
}

static bool parse_format(PcmStream *w, const uint8_t *fmt, uint32_t size)
{
    uint16_t tag = le16(fmt);
    w->channels = le16(fmt + 2);
    w->rate = le32(fmt + 4);
    w->bits = le16(fmt + 14);

    if (tag == 0xfffe) // WAVE_FORMAT_EXTENSIBLE
    {
        /* Only accept the standard PCM / IEEE float subtypes. A smaller
         * valid-bit count means the samples are left-aligned in their containers. */
        static const uint8_t suffix[] = {0, 0, 0, 0, 16, 0, 128, 0, 0, 170, 0, 56, 155, 113};

        if (size < 40 || le16(fmt + 16) < 22 || le16(fmt + 16) > size - 18 ||
            le16(fmt + 18) > w->bits || memcmp(fmt + 26, suffix, sizeof(suffix)))
        {
            return false;
        }

        tag = le16(fmt + 24);
    }

    w->floating = tag == 3;
    bool pcm = tag == 1 && (w->bits == 8 || w->bits == 16 || w->bits == 24 || w->bits == 32);
    uint32_t stride = w->channels * (w->bits / 8);
    return (pcm || (w->floating && w->bits == 32)) && (w->channels == 1 || w->channels == 2) &&
           w->rate >= 8000 && w->rate <= 192000 && le16(fmt + 12) == stride && le32(fmt + 8) == w->rate * stride;
}

const char *wav_open(PcmStream *w)
{
    uint8_t header[12];

    if (w->bytes < 12 || !read_at(w->fd, 0, header, sizeof(header)) || memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVE", 4))
    {
        return "Invalid WAV header";
    }

    /* Validate before seeking. The flat guest filesystem rejects seeks
     * past EOF. RIFF sizes exclude the first eight bytes of each chunk. */
    uint64_t end = 8ull + le32(header + 4);
    uint32_t bytes = 0;

    if (end > (uint64_t)w->bytes)
    {
        return "Truncated WAV file";
    }

    for (uint64_t pos = 12; pos + 8 <= end && (!w->rate || !w->wav.offset);)
    {
        uint8_t chunk[8];

        if (!read_at(w->fd, (off_t)pos, chunk, sizeof(chunk)))
        {
            return "WAV header read failed";
        }

        pos += 8;
        uint32_t size = le32(chunk + 4);

        if (size > end - pos)
        {
            return "Truncated WAV chunk";
        }

        if (!memcmp(chunk, "fmt ", 4))
        {
            uint8_t fmt[40];

            if (w->rate || size < 16 || !read_at(w->fd, (off_t)pos, fmt, size < sizeof(fmt) ? size : sizeof(fmt)) ||
                !parse_format(w, fmt, size))
            {
                return "Invalid or unsupported WAV format";
            }
        }
        else if (!memcmp(chunk, "data", 4) && !w->wav.offset)
        {
            w->wav.offset = (off_t)pos;
            bytes = size;
        }

        pos += size;
        pos += size & 1; // Word alignment. Never include padding in the samples.
    }

    unsigned stride = w->channels * (w->bits / 8);

    if (!stride || !bytes || bytes % stride)
    {
        return "Missing, empty or incomplete WAV data";
    }

    w->frames = bytes / stride;
    return NULL;
}

static int sample(const PcmStream *w, const uint8_t *src)
{
    if (w->floating)
    {
        /* The x86 and MIPS guests lack hardware floating point. Scale
         * IEEE binary32 to signed PCM using its integer significand:
         * (2^23 + fraction) * 2^(exponent - 127 - 23 + 15). Values below
         * one PCM unit truncate to zero, as do NaNs. Clip at full scale. */
        uint32_t bits = le32(src);
        unsigned exponent = (bits >> 23) & 255;
        unsigned fraction = bits & 0x7fffff;
        bool negative = bits >> 31;

        if (exponent < 112 || (exponent == 255 && fraction))
        {
            return 0;
        }

        if (exponent >= 127)
        {
            return negative ? -32768 : 32767;
        }

        int magnitude = (0x800000 | fraction) >> (135 - exponent);
        return negative ? -magnitude : magnitude;
    }

    if (w->bits == 8)
    {
        return (src[0] - 128) * 256;
    }

    /* Signed little-endian PCM. Keep the most significant 16 bits without
     * unaligned loads or a signed right shift on the guest. */
    unsigned high = le16(src + w->bits / 8 - 2);
    return (int)(high ^ 0x8000) - 32768;
}

bool wav_read(PcmStream *w, uint64_t first, int16_t *out, unsigned frames)
{
    unsigned width = w->bits / 8, stride = width * w->channels;

    if (!read_at(w->fd, w->wav.offset + (off_t)first * stride, w->wav.raw, frames * stride))
    {
        return false;
    }

    for (unsigned i = 0; i < frames; ++i)
    {
        const uint8_t *src = w->wav.raw + i * stride;
        out[2 * i] = (int16_t)sample(w, src);
        out[2 * i + 1] = w->channels == 1 ? out[2 * i] : (int16_t)sample(w, src + width);
    }

    return true;
}
