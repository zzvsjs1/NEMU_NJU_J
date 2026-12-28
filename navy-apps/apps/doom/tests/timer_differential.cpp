#include "mcu.h"
#include "mcu_timer.h"
#include "navy_timer.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>

// The reference object is compiled from the upstream backend with only its
// public symbols renamed, so both implementations see the same bus operations.
extern decltype(TIMER_Init) Reference_Init;
extern decltype(TIMER_Reset) Reference_Reset;
extern decltype(TIMER_NotifyRomsetChange) Reference_NotifyRomsetChange;
extern decltype(TIMER_WriteFRT) Reference_WriteFRT;
extern decltype(TIMER_ReadFRT) Reference_ReadFRT;
extern decltype(TIMER_WriteTMR) Reference_WriteTMR;
extern decltype(TIMER_ReadTMR) Reference_ReadTMR;
extern decltype(TIMER_Clock) Reference_Clock;

struct TimerPair
{
    std::unique_ptr<mcu_t> cpu = std::make_unique<mcu_t>();
    std::unique_ptr<mcu_t> ref_cpu = std::make_unique<mcu_t>();
    mcu_timer_t timer{}, ref{};
    uint64_t cycles = 0;

    explicit TimerPair(bool mk1)
    {
        cpu->exception_pending = ref_cpu->exception_pending = static_cast<MCU_Exception_Source>(-1);
        cpu->is_mk1 = ref_cpu->is_mk1 = mk1;
        cpu->timer = &timer;
        ref_cpu->timer = &ref;

        TIMER_Init(timer, *cpu);
        Reference_Init(ref, *ref_cpu);
        TIMER_NotifyRomsetChange(timer);
        Reference_NotifyRomsetChange(ref);

        reset();
    }

    void reset()
    {
        TIMER_Reset(timer);
        Reference_Reset(ref);
    }

    void equal(const char *kind, unsigned address, unsigned actual, unsigned expected) const
    {
        if (actual != expected)
        {
            std::fprintf(stderr, "%s at cycle %llu, address/source %#x: got %#x, expected %#x\n", kind, static_cast<unsigned long long>(cycles),
                         address, actual, expected);
            std::exit(1);
        }
    }

    void check_irqs() const
    {
        for (int i = 0; i < INTERRUPT_SOURCE_MAX; ++i)
        {
            auto source = static_cast<MCU_Interrupt_Source>(i);
            equal("IRQ", i, cpu->interrupt_pending.Contains(source), ref_cpu->interrupt_pending.Contains(source));
        }
    }

    void advance(uint64_t delta)
    {
        cycles += delta;
        cpu->cycles = ref_cpu->cycles = cycles;

        Navy_TimerAdvance(timer, cycles);
        Reference_Clock(ref, cycles);

        check_irqs();
    }

    // Locate the first newly asserted line by stepping a snapshot of the eager
    // reference one MCU cycle at a time. The forecast itself must not advance it.
    void check_forecast(unsigned horizon)
    {
        const uint64_t forecast = Navy_TimerNextIRQCycle(timer);
        auto copy = ref;
        const auto pending = ref_cpu->interrupt_pending;

        for (unsigned delta = 1; delta <= horizon; ++delta)
        {
            Reference_Clock(copy, cycles + delta);

            if (ref_cpu->interrupt_pending.Size() != pending.Size())
            {
                if (forecast != cycles + delta)
                {
                    std::fprintf(stderr, "IRQ forecast at %llu: got %llu, expected %llu\n", static_cast<unsigned long long>(cycles),
                                 static_cast<unsigned long long>(forecast), static_cast<unsigned long long>(cycles + delta));
                    std::exit(1);
                }

                ref_cpu->interrupt_pending = pending;
                return;
            }
        }

        equal("spurious forecast in horizon", horizon, forecast <= cycles + horizon, false);
    }

    void write(unsigned address, uint8_t value)
    {
        if (address >= DEV_TMR_TCR)
        {
            TIMER_WriteTMR(timer, address, value);
            Reference_WriteTMR(ref, address, value);
        }
        else
        {
            TIMER_WriteFRT(timer, address, value);
            Reference_WriteFRT(ref, address, value);
        }

        check_irqs();
    }

    void write16(unsigned high, uint16_t value)
    {
        write(high, static_cast<uint8_t>(value >> 8));
        write(high + 1, static_cast<uint8_t>(value));
    }

    uint8_t read(unsigned address)
    {
        const bool tmr = address >= DEV_TMR_TCR;
        uint8_t actual = tmr ? TIMER_ReadTMR(timer, address) : TIMER_ReadFRT(timer, address);
        uint8_t expected = tmr ? Reference_ReadTMR(ref, address) : Reference_ReadFRT(ref, address);

        equal("MMIO", address, actual, expected);

        return actual;
    }

    void scan()
    {
        for (unsigned base : {0x10u, 0x20u, 0x30u})
        {
            for (unsigned offset = 0; offset <= 9; ++offset)
                read(base + offset);
        }

        for (unsigned address = DEV_TMR_TCR; address <= DEV_TMR_TCNT; ++address)
            read(address);
    }
};

static void test_boundaries(bool mk1)
{
    TimerPair t(mk1);

    // Delayed observation of free-running counters must still expose wrap and
    // sticky compare flags when the guest first enables the interrupts.
    t.advance(2'000'001);
    t.scan();

    t.write(DEV_FRT1_TCR, 0x70);
    t.advance(1);
    t.advance(2);
    t.advance(6);

    // Both compares match on rollover; an unread status cannot clear a flag.
    t.write(DEV_FRT1_TCSR, 0);
    t.write16(DEV_FRT1_FRCH, 0xffff);
    t.advance(16);

    t.write(DEV_FRT1_TCSR, 0);
    t.read(DEV_FRT1_TCSR);
    t.write(DEV_FRT1_TCSR, 0);
    t.read(DEV_FRT1_TCSR);

    // Read high latches low across clock ticks; another timer uses the same latch.
    t.write16(DEV_FRT1_FRCH, 0x12ff);
    t.read(DEV_FRT1_FRCH);
    t.advance(1024);
    t.read(DEV_FRT1_FRCL);

    t.write(DEV_FRT3_ICRH, 0x5a);
    t.read(DEV_FRT1_FRCL);

    for (unsigned mode = 0; mode < 4; ++mode)
    {
        t.write(DEV_FRT2_TCR, 0x70 | mode);
        t.write16(DEV_FRT2_OCRAH, 2);
        t.write16(DEV_FRT2_OCRBH, 2);
        t.write16(DEV_FRT2_FRCH, 1);
        t.write(DEV_FRT2_TCSR, 1); // Clear counter on A.

        t.advance(193);
        t.scan();
    }

    for (unsigned mode = 0; mode < 8; ++mode)
    {
        for (uint8_t clear : {0x00, 0x08, 0x10, 0x18})
        {
            t.write(DEV_TMR_TCR, 0xe0 | clear | mode);
            t.write(DEV_TMR_TCSR, 0);
            t.write(DEV_TMR_TCORA, 0xff);
            t.write(DEV_TMR_TCORB, 0xff);
            t.write(DEV_TMR_TCNT, 0xfe);

            t.advance(4097);
            t.scan();
        }
    }

    // An acknowledged request with its status flag still set reappears on
    // the next prescaler tick. Changing the flag without a status read differs.
    t.write(DEV_TMR_TCR, 0x41);
    t.write(DEV_TMR_TCORA, 0);
    t.write(DEV_TMR_TCNT, 0);

    t.check_forecast(128);
    t.advance(16);
    t.equal("test setup IRQ", INTERRUPT_SOURCE_TIMER_CMIA, t.cpu->interrupt_pending.Contains(INTERRUPT_SOURCE_TIMER_CMIA), 1);

    t.cpu->interrupt_pending.Exclude(INTERRUPT_SOURCE_TIMER_CMIA);
    t.ref_cpu->interrupt_pending.Exclude(INTERRUPT_SOURCE_TIMER_CMIA);
    t.check_forecast(128);

    for (int i = 0; i < 16; ++i)
        t.advance(1);

    t.equal("reasserted IRQ", INTERRUPT_SOURCE_TIMER_CMIA, t.cpu->interrupt_pending.Contains(INTERRUPT_SOURCE_TIMER_CMIA), 1);

    t.read(DEV_TMR_TCSR);
    t.write(DEV_TMR_TCSR, 0);
    t.scan();
}

static void test_compare_forecasts(bool mk1)
{
    for (unsigned base : {0x10u, 0x20u, 0x30u})
    {
        TimerPair t(mk1);
        t.advance(37);
        t.write16(base + 2, 0xfffc);
        t.write16(base + 4, 0xfffe);
        t.write16(base + 6, 0xffff);
        t.write(base, 0x72); // Compare A, B and overflow, divided by 32.

        for (unsigned i = 0; i < 300; ++i)
        {
            t.check_forecast(65);
            t.advance(1);
        }

        t.read(base + 1);
        t.write(base + 1, 1); // Enable clear on compare A.
        t.write16(base + 2, 0);
        t.write16(base + 4, 2);
        t.write16(base + 6, 3);
        t.write(base, 0x40); // B is unreachable after clear on A.

        t.check_forecast(2048);
        t.advance(2048);
        t.read(base + 1);

        t.write16(base + 6, 1);
        t.check_forecast(64); // Reprogramming B must move the next deadline.
    }
}

static void test_interleaved_mmio(bool mk1)
{
    TimerPair t(mk1);
    std::mt19937 random(0x53433535);

    for (int i = 0; i < 6000; ++i)
    {
        unsigned base = 0x10 * (1 + random() % 3);
        unsigned address = random() % 3 == 0 ? DEV_TMR_TCR + random() % 5 : base + random() % 10;

        if (random() % 3 == 0)
            t.read(address);
        else
            t.write(address, static_cast<uint8_t>(random()));

        t.advance(random() % 257);

        if (i % 127 == 0)
        {
            t.check_forecast(4096);
            t.scan();
        }
    }

    t.scan();
}

int main()
{
    for (bool mk1 : {true, false})
    {
        test_boundaries(mk1);
        test_compare_forecasts(mk1);
        test_interleaved_mmio(mk1);
    }

    std::puts("SC-55 timer MMIO and interrupt differential passed");
}
