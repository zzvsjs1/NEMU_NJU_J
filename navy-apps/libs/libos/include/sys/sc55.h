#ifndef NAVY_SYS_SC55_H
#define NAVY_SYS_SC55_H

#include <stdint.h>
#include "ioctl_request.h"

/* Pass a uint32_t * containing the rate in Hz once per open session. */
#define SC55_SET_SAMPLE_RATE NAVY_IOCTL_WRITE(3, uint32_t)

/* Number of MIDI bytes waiting for the firmware's receiver, as a uint32_t.
 * Only rendering PCM advances the device. Querying the queue consumes nothing. */
#define SC55_GET_PENDING NAVY_IOCTL_READ(5, uint32_t)

#endif
