#pragma once

#include "mcu.h"
#include "mcu_timer.h"

// Commit the deferred register state and compute the next possible assertion.
void Navy_TimerUpdateClock(mcu_timer_t &timer, uint64_t cycles);

inline void Navy_TimerAdvanceStep(mcu_timer_t &timer, const mcu_t &mcu, uint64_t cycles)
{
    // begin() snapshots the pending bitset. A CPU acknowledgement can expose
    // a previously latched timer request at the very next peripheral tick.
    if (cycles < timer.next_irq && cycles / 2 >= timer.cycles && timer.last_pending == mcu.interrupt_pending.begin())
    {
        timer.cycles = cycles / 2;
        return;
    }

    Navy_TimerUpdateClock(timer, cycles);
}
