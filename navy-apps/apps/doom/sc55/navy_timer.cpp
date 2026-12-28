#include "navy_timer.h"
#include "navy_timer_step.h"

// The same upstream tick routines also serve the out-of-line bulk adapter.
// Keep the normal MCU path as a single loop even when GCC shares tick bodies.
[[gnu::always_inline]] inline void TIMER_ClockFrt(mcu_timer_t &, int);
[[gnu::always_inline]] inline void TIMER_ClockTmr(mcu_timer_t &);

// Keep the upstream register logic, including the shared FRT byte latch and the
// read-before-clear protocol. Only MMIO entry and clock advancement change.
#define TIMER_Reset Navy_UpstreamReset
#define TIMER_Clock Navy_UpstreamTimerClock
#define TIMER_ReadFRT Navy_UpstreamReadFRT
#define TIMER_WriteFRT Navy_UpstreamWriteFRT
#define TIMER_ReadTMR Navy_UpstreamReadTMR
#define TIMER_WriteTMR Navy_UpstreamWriteTMR
#include "generated/mcu_timer.cpp"
#undef TIMER_WriteTMR
#undef TIMER_ReadTMR
#undef TIMER_WriteFRT
#undef TIMER_ReadFRT
#undef TIMER_Clock
#undef TIMER_Reset

#include <algorithm>

namespace
{
constexpr unsigned frt_irq_mask = FRT_TCR_OVIE | FRT_TCR_OCIEA | FRT_TCR_OCIEB;
constexpr unsigned tmr_irq_mask = TMR_TCR_OVIE | TMR_TCR_CMIEA | TMR_TCR_CMIEB;

// A tick compares the old count, then clears or increments it. Before the
// first automatic clear the counter can wrap naturally (software may have
// written a count above the clear point). After that it repeats [0, clear].
template <unsigned modulus> struct CounterRun
{
    const unsigned start;
    const unsigned clear;
    const unsigned first_clear;

    CounterRun(unsigned start_count, unsigned clear_count)
        : start(start_count), clear(clear_count), first_clear(((clear_count - start_count) & (modulus - 1)) + 1)
    {
    }

    uint64_t match_tick(unsigned value) const
    {
        const unsigned first = ((value - start) & (modulus - 1)) + 1;

        if (clear == modulus || first <= first_clear)
            return first;

        return value <= clear ? first_clear + value + 1 : UINT64_MAX;
    }

    uint64_t overflow_tick() const
    {
        // Clearing at the maximum count suppresses the overflow flag.
        return clear == modulus || start > clear ? modulus - start : UINT64_MAX;
    }

    unsigned finish(uint64_t ticks) const
    {
        if (clear == modulus || ticks < first_clear)
            return (start + ticks) & (modulus - 1);

        const uint64_t after_clear = ticks - first_clear;
        return after_clear <= clear ? after_clear : after_clear % (clear + 1);
    }
};

CounterRun<65536> counter_run(const frt_t &frt)
{
    return {frt.frc, (frt.tcsr & FRT_TCSR_CCLRA) ? unsigned(frt.ocra) : 65536u};
}

CounterRun<256> counter_run(const tmr_t &tmr)
{
    switch (tmr.tcr & (TMR_TCR_CCLR0 | TMR_TCR_CCLR1))
    {
    case TMR_TCR_CCLR0:
        return {tmr.tcnt, tmr.tcora};
    case TMR_TCR_CCLR1:
        return {tmr.tcnt, tmr.tcorb};
    default:
        return {tmr.tcnt, 256};
    }
}

struct Sources
{
    MCU_Interrupt_Source overflow;
    MCU_Interrupt_Source compare_a;
    MCU_Interrupt_Source compare_b;
};

Sources frt_sources(unsigned index)
{
    return {static_cast<MCU_Interrupt_Source>(INTERRUPT_SOURCE_FRT0_FOVI + index * 4),
            static_cast<MCU_Interrupt_Source>(INTERRUPT_SOURCE_FRT0_OCIA + index * 4),
            static_cast<MCU_Interrupt_Source>(INTERRUPT_SOURCE_FRT0_OCIB + index * 4)};
}

constexpr Sources tmr_sources{INTERRUPT_SOURCE_TIMER_OVI, INTERRUPT_SOURCE_TIMER_CMIA, INTERRUPT_SOURCE_TIMER_CMIB};

// Each timer uses the same three bit positions for its interrupt enables and
// status flags. The two families put the triplet at different offsets.
template <unsigned ovf, unsigned a, unsigned b, unsigned modulus>
void latch_events(mcu_t &mcu, uint8_t &status, unsigned enables, const Sources sources, CounterRun<modulus> run, unsigned compare_a,
                  unsigned compare_b, uint64_t ticks)
{
    if (run.overflow_tick() <= ticks)
        status |= ovf;

    if (run.match_tick(compare_a) <= ticks)
        status |= a;

    if (run.match_tick(compare_b) <= ticks)
        status |= b;

    const unsigned active = status & enables;

    if (active & ovf)
        MCU_Interrupt_SetRequest(mcu, sources.overflow, true);

    if (active & a)
        MCU_Interrupt_SetRequest(mcu, sources.compare_a, true);

    if (active & b)
        MCU_Interrupt_SetRequest(mcu, sources.compare_b, true);
}

// Short intervals dominate while the H8 is awake. Keep the upstream inline
// single-tick path there. For longer intervals compute all flags and counts
// in constant time, including any number of auto-clears or natural wraps.
void advance_frt(mcu_timer_t &timer, unsigned index, uint64_t target, bool signal_irq = true)
{
    auto &frt = timer.frt[index];

    if (frt.deadline >= target)
        return;

    const uint64_t elapsed = target - frt.deadline;

    if (signal_irq && elapsed <= 2u * frt.stride)
    {
        TIMER_ClockFrt(timer, index);
        frt.deadline += frt.stride;

        if (frt.deadline < target)
        {
            TIMER_ClockFrt(timer, index);
            frt.deadline += frt.stride;
        }

        return;
    }

    const uint64_t ticks = 1 + (elapsed - 1) / frt.stride;
    const auto run = counter_run(frt);

    latch_events<FRT_TCSR_OVF, FRT_TCSR_OCFA, FRT_TCSR_OCFB>(*timer.mcu, frt.tcsr, signal_irq ? frt.tcr : 0, frt_sources(index), run, frt.ocra,
                                                             frt.ocrb, ticks);

    frt.frc = run.finish(ticks);
    frt.deadline += ticks * frt.stride;
}

void advance_tmr(mcu_timer_t &timer, uint64_t target, bool signal_irq = true)
{
    auto &tmr = timer.tmr;

    if (tmr.deadline >= target)
        return; // A stopped TMR has deadline UINT64_MAX.

    const uint64_t elapsed = target - tmr.deadline;

    if (signal_irq && elapsed <= 2u * tmr.stride)
    {
        TIMER_ClockTmr(timer);
        tmr.deadline += tmr.stride;

        if (tmr.deadline < target)
        {
            TIMER_ClockTmr(timer);
            tmr.deadline += tmr.stride;
        }

        return;
    }

    const uint64_t ticks = 1 + (elapsed - 1) / tmr.stride;
    const auto run = counter_run(tmr);

    latch_events<TMR_TCSR_OVF, TMR_TCSR_CMFA, TMR_TCSR_CMFB>(*timer.mcu, tmr.tcsr, signal_irq ? tmr.tcr : 0, tmr_sources, run, tmr.tcora, tmr.tcorb,
                                                             ticks);

    tmr.tcnt = run.finish(ticks);
    tmr.deadline += ticks * tmr.stride;
}

// Reset leaves timer.cycles intact and resets all FRT deadlines to zero. A
// read immediately after reset must see reset values, even late in emulation.
// Advance always consumes a due zero deadline, so a positive deadline older
// than timer.cycles unambiguously identifies deferred ticks without side state.
void sync_frt(mcu_timer_t &timer, uint32_t address)
{
    const unsigned index = (address >> 4) - 1;

    if (index < 3 && timer.frt[index].deadline != 0)
        advance_frt(timer, index, timer.cycles, false);
}

void sync_tmr(mcu_timer_t &timer)
{
    if (timer.tmr.deadline != 0)
        advance_tmr(timer, timer.cycles, false);
}

void settle_previous_ticks(mcu_timer_t &timer)
{
    for (unsigned i = 0; i < 3; ++i)
    {
        if (timer.frt[i].deadline != 0)
            advance_frt(timer, i, timer.cycles, false);
    }

    sync_tmr(timer);
}

template <unsigned ovf, unsigned a, unsigned b, unsigned modulus>
uint64_t irq_cycle(const mcu_t &mcu, unsigned enables, unsigned status, uint64_t deadline, unsigned stride, Sources sources, CounterRun<modulus> run,
                   unsigned compare_a, unsigned compare_b)
{
    uint64_t tick = UINT64_MAX;

    if ((enables & ovf) && !mcu.interrupt_pending.Contains(sources.overflow))
        tick = status & ovf ? 1 : run.overflow_tick();

    if ((enables & a) && !mcu.interrupt_pending.Contains(sources.compare_a))
        tick = std::min(tick, (status & a) ? uint64_t(1) : run.match_tick(compare_a));

    if ((enables & b) && !mcu.interrupt_pending.Contains(sources.compare_b))
        tick = std::min(tick, (status & b) ? uint64_t(1) : run.match_tick(compare_b));

    if (tick == UINT64_MAX)
        return UINT64_MAX;

    // TIMER_Clock consumes deadlines strictly below floor(mcu_cycles / 2).
    // First compare on tick k therefore becomes observable at 2*(d+(k-1)*s+1).
    const uint64_t offset = (tick - 1) * stride + 1;

    if (deadline > UINT64_MAX / 2 - offset)
        return UINT64_MAX;

    return 2 * (deadline + offset);
}
} //namespace

static uint64_t predict_irq(const mcu_timer_t &timer)
{
    uint64_t next = UINT64_MAX;

    for (unsigned i = 0; i < 3; ++i)
    {
        const auto &frt = timer.frt[i];

        if (frt.tcr & frt_irq_mask)
        {
            next = std::min(next, irq_cycle<FRT_TCSR_OVF, FRT_TCSR_OCFA, FRT_TCSR_OCFB>(*timer.mcu, frt.tcr, frt.tcsr, frt.deadline, frt.stride,
                                                                                        frt_sources(i), counter_run(frt), frt.ocra, frt.ocrb));
        }
    }

    const auto &tmr = timer.tmr;

    if ((tmr.tcr & tmr_irq_mask) && tmr.stride != 0)
    {
        next = std::min(next, irq_cycle<TMR_TCSR_OVF, TMR_TCSR_CMFA, TMR_TCSR_CMFB>(*timer.mcu, tmr.tcr, tmr.tcsr, tmr.deadline, tmr.stride,
                                                                                    tmr_sources, counter_run(tmr), tmr.tcora, tmr.tcorb));
    }

    return next;
}

void TIMER_Reset(mcu_timer_t &timer)
{
    Navy_UpstreamReset(timer);
    timer.next_irq = 0;
}

void Navy_TimerUpdateClock(mcu_timer_t &timer, uint64_t cycles)
{
    // Catch up the old interval without delivering an IRQ that the CPU may
    // already have acknowledged between this clock and the previous one.
    settle_previous_ticks(timer);

    timer.cycles = cycles / 2;

    for (unsigned i = 0; i < 3; ++i)
        advance_frt(timer, i, timer.cycles);

    advance_tmr(timer, timer.cycles);

    timer.last_pending = timer.mcu->interrupt_pending.begin();

    // A zero deadline immediately after reset must be consumed by the next
    // positive clock before MMIO can distinguish old progress from reset.
    timer.next_irq = (timer.frt[0].deadline && timer.frt[1].deadline && timer.frt[2].deadline && timer.tmr.deadline) ? predict_irq(timer) : 0;
}

void TIMER_Clock(mcu_timer_t &timer, uint64_t cycles)
{
    Navy_TimerUpdateClock(timer, cycles);
}

void Navy_TimerAdvance(mcu_timer_t &timer, uint64_t cycles)
{
    Navy_TimerAdvanceStep(timer, *timer.mcu, cycles);
}

uint64_t Navy_TimerNextIRQCycle(const mcu_timer_t &timer)
{
    if (timer.next_irq && timer.last_pending == timer.mcu->interrupt_pending.begin())
        return timer.next_irq;

    // A read-only query may follow configuration writes, reset, or an IRQ
    // acknowledgement without an intervening H8 quantum.
    auto current = timer;
    settle_previous_ticks(current);

    return predict_irq(current);
}

uint8_t TIMER_ReadFRT(mcu_timer_t &timer, uint32_t address)
{
    sync_frt(timer, address);

    return Navy_UpstreamReadFRT(timer, address);
}

void TIMER_WriteFRT(mcu_timer_t &timer, uint32_t address, uint8_t data)
{
    sync_frt(timer, address);

    Navy_UpstreamWriteFRT(timer, address, data);
    timer.next_irq = 0;
}

uint8_t TIMER_ReadTMR(mcu_timer_t &timer, uint32_t address)
{
    sync_tmr(timer);

    return Navy_UpstreamReadTMR(timer, address);
}

void TIMER_WriteTMR(mcu_timer_t &timer, uint32_t address, uint8_t data)
{
    sync_tmr(timer);

    Navy_UpstreamWriteTMR(timer, address, data);
    timer.next_irq = 0;
}
