#include "navy_sleep.h"
#include "navy_timer.h"
#include "mcu.h"
#include "mcu_timer.h"
#include "pcm.h"

#include <algorithm>

namespace
{
// UART and timer deadlines are inclusive. A zero deadline is already due.
uint64_t before(uint64_t deadline)
{
    return deadline ? deadline - 1 : 0;
}
} // namespace

uint64_t Navy_SkipSleepSteps(mcu_t &mcu)
{
    // MCU_Step checks traps and interrupt priority before it checks sleep.
    // Leave even masked requests to the firmware's original priority logic.
    if (!mcu.sleep || mcu.romset != Romset::MK1 || mcu.ex_ignore || mcu.exception_pending >= 0 || mcu.trapa_pending.Size() ||
        mcu.interrupt_pending.Size() || mcu.pcm->enable_oversampling)
    {
        return 0;
    }

    // PCM_Update emits its next frame on a strict comparison. Ending exactly
    // at pcm.cycles is safe; the first step beyond it must run normally.
    uint64_t last_safe = mcu.pcm->cycles;

    const uint8_t control = mcu.dev_register[DEV_SCR];
    const uint8_t status = mcu.dev_register[DEV_SSR];

    if ((control & 0x10) && !(status & 0x40) && mcu.uart_read_ptr != mcu.uart_write_ptr)
        last_safe = std::min(last_safe, before(mcu.uart_rx_delay));

    if ((control & 0x20) && !(status & 0x80))
        last_safe = std::min(last_safe, before(mcu.uart_tx_delay));

    // MCU_UpdateAnalog starts a new conversion or clears a stale deadline on
    // the next quantum. A running conversion completes strictly after its end.
    if (mcu.dev_register[DEV_ADCSR] & 0x20)
    {
        last_safe = std::min(last_safe, mcu.analog_end_time);
    }
    else if (mcu.analog_end_time)
    {
        return 0;
    }

    constexpr uint64_t step_cycles = 12;

    if (last_safe <= mcu.cycles || last_safe - mcu.cycles < step_cycles)
        return 0;

    last_safe = std::min(last_safe, before(Navy_TimerNextIRQCycle(*mcu.timer)));

    if (last_safe <= mcu.cycles)
        return 0;

    uint64_t steps = (last_safe - mcu.cycles) / step_cycles;

    if (mcu.ga_lcd_counter > 0)
    {
        // The final decrement toggles a gate-array IRQ. It belongs in MCU_Step.
        steps = std::min(steps, static_cast<uint64_t>(mcu.ga_lcd_counter - 1));
    }

    if (steps)
    {
        mcu.cycles += steps * step_cycles;
        Navy_TimerAdvance(*mcu.timer, mcu.cycles);

        if (mcu.ga_lcd_counter > 0)
            mcu.ga_lcd_counter -= static_cast<int>(steps);
    }

    return steps;
}
