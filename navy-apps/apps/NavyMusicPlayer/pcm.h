#ifndef NAVY_MUSIC_PLAYER_PCM_H
#define NAVY_MUSIC_PLAYER_PCM_H

#include "browser.h"
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C"
{
#endif

    /* Both decoders feed the same small window of interleaved stereo S16.
     * Window and codec storage live on the heap, never on the guest stack. */
    enum { PCM_WINDOW = 1024 };

    struct Flac;

    typedef struct
    {
        MusicFormat format;
        uint32_t rate;
        uint64_t frames;
        uint16_t channels, bits;
        bool floating;

        int fd;
        off_t bytes;
        union
        {
            struct
            {
                off_t offset;
                uint8_t raw[PCM_WINDOW * 8]; // At most two 32-bit samples per frame.
            } wav;
            struct Flac *flac;
        };

        uint64_t first;
        unsigned count;
        int16_t samples[PCM_WINDOW * 2];
    } PcmStream;

    /* Only a successful open replaces *out. Positions are measured in
     * hundredths of a source frame. A negative render result means I/O or
     * decoding failed, distinct from a short final block. */
    const char *pcm_open(PcmStream **out, const char *path, MusicFormat format);
    void pcm_close(PcmStream *stream);
    int pcm_render(PcmStream *stream, uint64_t position, int speed, int16_t *pcm, int capacity);

    /* Backend reads always fill the requested, in-range span or fail. */
    const char *wav_open(PcmStream *stream);
    bool wav_read(PcmStream *stream, uint64_t first, int16_t *out, unsigned frames);
    const char *flac_open(PcmStream *stream);
    bool flac_read(PcmStream *stream, uint64_t first, int16_t *out, unsigned frames);
    void flac_close(struct Flac *flac);

#ifdef __cplusplus
}
#endif

#endif
