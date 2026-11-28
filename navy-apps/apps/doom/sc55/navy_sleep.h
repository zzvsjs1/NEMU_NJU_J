#pragma once

#include <cstdint>

struct mcu_t;

/* Skip whole 12-cycle quanta while the sleeping Mk I has no observable event.
 * The caller executes MCU_Step immediately afterwards for the next boundary.
 * Returns the number of quanta skipped, including zero when normal stepping
 * is required. The timer and PCM must already be wired and the firmware booted. */
uint64_t Navy_SkipSleepSteps(mcu_t &mcu);
