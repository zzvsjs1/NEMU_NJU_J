#ifndef NAVY_SYS_AUDIO_H
#define NAVY_SYS_AUDIO_H

#include <stdint.h>
#include "ioctl_request.h"

/* Fixed-width argument to ioctl(fd, AUDIO_SET_CONFIG, &config) on every ISA.
 * Playback uses interleaved signed 16-bit samples in native byte order.
 */
typedef struct
{
    uint32_t freq;
    uint32_t channels;
    uint32_t samples; /* Frames per callback, independent of the byte queue. */
} AudioConfig;

#define AUDIO_SET_CONFIG NAVY_IOCTL_WRITE(1, AudioConfig)

/* The native backend matches the default NEMU buffer size advertised by libam. */
enum { NAVY_AUDIO_BUFSIZE = 64 * 1024 };

/* AM takes a signed rate. SDL supports up to eight channels and stores
 * the number of frames in a 16-bit field. Check before resetting a stream. */
static inline int audio_config_valid(const AudioConfig *cfg)
{
    return cfg->freq > 0 && cfg->freq <= INT32_MAX &&
           cfg->channels > 0 && cfg->channels <= 8 &&
           cfg->samples > 0 && cfg->samples <= UINT16_MAX;
}

#endif
