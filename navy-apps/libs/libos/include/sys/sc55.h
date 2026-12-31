#pragma once

#include "synth.h"

/* Preserve the original /dev/sc55 requests for existing applications. */
#define SC55_SET_SAMPLE_RATE SYNTH_SET_SAMPLE_RATE
#define SC55_GET_PENDING SYNTH_GET_PENDING
