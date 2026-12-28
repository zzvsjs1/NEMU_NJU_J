#ifndef NAVY_SYS_SYNTH_H
#define NAVY_SYS_SYNTH_H

#include <stddef.h>
#include <stdint.h>
#include "ioctl_request.h"

enum
{
    SYNTH_MODEL_SC55 = 0,
    SYNTH_MODEL_SC88PRO = 1,
    SYNTH_MODEL_SD90 = 2,
    SYNTH_MODEL_COUNT
};

#define SYNTH_PATH_SC55 "/dev/sc55"
#define SYNTH_PATH_SC88PRO "/dev/sc88pro"
#define SYNTH_PATH_SD90 "/dev/sd90"

static inline const char *synth_model_path(uint32_t model)
{
    switch (model)
    {
    case SYNTH_MODEL_SC55:
        return SYNTH_PATH_SC55;
    case SYNTH_MODEL_SC88PRO:
        return SYNTH_PATH_SC88PRO;
    case SYNTH_MODEL_SD90:
        return SYNTH_PATH_SD90;
    default:
        return NULL;
    }
}

static inline uint32_t synth_model_rate(uint32_t model)
{
    switch (model)
    {
    case SYNTH_MODEL_SC55:
    case SYNTH_MODEL_SC88PRO:
        return 32000;
    case SYNTH_MODEL_SD90:
        return 44100;
    default:
        return 0;
    }
}

/* Open each model's path with O_RDWR. All requests take a uint32_t *.
 * Set the sample rate in Hz once per session. SC-88Pro and SD-90 require
 * their native rate. SC-55 also accepts other output rates. */
#define SYNTH_SET_SAMPLE_RATE NAVY_IOCTL_WRITE(3, uint32_t)

/* Select the input for subsequent MIDI writes after setting the rate.
 * Port A (0) is the default. Port B (1) requires SC-88Pro or SD-90. */
#define SYNTH_SET_PORT NAVY_IOCTL_WRITE(7, uint32_t)

/* Total MIDI bytes queued on this device across both inputs. Only rendering
 * PCM advances the device. Querying the queue consumes nothing. */
#define SYNTH_GET_PENDING NAVY_IOCTL_READ(5, uint32_t)

#endif
