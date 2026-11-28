#include "headless_lcd.h"
#include "mcu.h"
#include "mcu_timer.h"
#include "navy_sleep.h"
#include "pcm.h"
#include "submcu.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

struct Machine
{
    mcu_t cpu{};
    pcm_t pcm{};
    mcu_timer_t timer{};
    submcu_t submcu{};
    lcd_t lcd{};
    unsigned samples = 0;
    AudioFrame<int32_t> last{};

    Machine()
    {
        MCU_Init(cpu, submcu, pcm, timer, lcd);
        SM_Init(submcu, cpu);
        PCM_Init(pcm, cpu);
        TIMER_Init(timer, cpu);

        MCU_SetRomset(cpu, Romset::MK1);
        TIMER_Reset(timer);

        cpu.exception_pending = static_cast<MCU_Exception_Source>(-1);
        cpu.sleep = 1;

        cpu.callback_userdata = this;
        cpu.sample_callback = [](void *user, const AudioFrame<int32_t> &sample)
        {
            auto &machine = *static_cast<Machine *>(user);
            ++machine.samples;
            machine.last = sample;
        };

        pcm.enable_oversampling = false;
        pcm.cycles = 120;
    }
};

static void require(bool condition, const char *scenario, const char *observable)
{
    if (!condition)
    {
        std::fprintf(stderr, "%s: %s differs from the reference\n", scenario, observable);
        std::exit(1);
    }
}

static void compare(const char *name, Machine &a, Machine &b)
{
    require(a.cpu.cycles == b.cpu.cycles && a.cpu.sleep == b.cpu.sleep && a.cpu.pc == b.cpu.pc, name, "MCU");
    require(a.samples == b.samples && a.last.left == b.last.left && a.last.right == b.last.right && a.pcm.cycles == b.pcm.cycles &&
                a.pcm.tv_counter == b.pcm.tv_counter,
            name, "PCM");
    require(a.cpu.ga_lcd_counter == b.cpu.ga_lcd_counter && a.cpu.ga_int_trigger == b.cpu.ga_int_trigger && a.cpu.ga_int[1] == b.cpu.ga_int[1], name,
            "LCD");
    require(a.cpu.analog_end_time == b.cpu.analog_end_time && a.cpu.uart_read_ptr == b.cpu.uart_read_ptr && a.cpu.uart_rx_byte == b.cpu.uart_rx_byte,
            name, "ADC / UART");
    require(std::memcmp(a.cpu.dev_register, b.cpu.dev_register, sizeof(a.cpu.dev_register)) == 0 &&
                std::memcmp(a.cpu.ad_val, b.cpu.ad_val, sizeof(a.cpu.ad_val)) == 0,
            name, "registers");

    for (int i = 0; i < INTERRUPT_SOURCE_MAX; ++i)
    {
        auto source = static_cast<MCU_Interrupt_Source>(i);
        require(a.cpu.interrupt_pending.Contains(source) == b.cpu.interrupt_pending.Contains(source), name, "IRQ");
    }

    for (unsigned base : {0x10u, 0x20u, 0x30u})
    {
        for (unsigned offset = 0; offset <= 9; ++offset)
            require(TIMER_ReadFRT(a.timer, base + offset) == TIMER_ReadFRT(b.timer, base + offset), name, "FRT");
    }

    for (unsigned address = DEV_TMR_TCR; address <= DEV_TMR_TCNT; ++address)
        require(TIMER_ReadTMR(a.timer, address) == TIMER_ReadTMR(b.timer, address), name, "TMR");
}

using Configure = void (*)(Machine &);

// Compare both the skipped interval and the following real step. A bound that's
// one quantum late loses an event; a bound that's one early wastes the last safe step.
static void boundary(const char *name, uint64_t safe_steps, Configure configure)
{
    auto candidate = std::make_unique<Machine>();
    auto baseline = std::make_unique<Machine>();
    configure(*candidate);
    configure(*baseline);

    uint64_t steps = Navy_SkipSleepSteps(candidate->cpu);
    require(steps == safe_steps, name, "event boundary");

    for (uint64_t i = 0; i < steps; ++i)
        MCU_Step(baseline->cpu);

    compare(name, *candidate, *baseline);

    MCU_Step(candidate->cpu);
    MCU_Step(baseline->cpu);
    compare(name, *candidate, *baseline);
}

static void guard(const char *name, Configure configure)
{
    auto candidate = std::make_unique<Machine>();
    configure(*candidate);

    require(Navy_SkipSleepSteps(candidate->cpu) == 0 && candidate->cpu.cycles == 0, name, "fallback");
}

int main()
{
    boundary("PCM strict deadline", 2, [](Machine &m) { m.pcm.cycles = 24; });
    boundary("PCM between quanta", 1, [](Machine &m) { m.pcm.cycles = 23; });

    boundary("LCD transition", 2,
             [](Machine &m)
             {
                 m.cpu.ga_lcd_counter = 3;
                 m.cpu.ga_int_enable = 2;
             });

    boundary("UART RX inclusive deadline", 1,
             [](Machine &m)
             {
                 MCU_PostUART(m.cpu, 0x91);
                 m.cpu.dev_register[DEV_SCR] = 0x50;
                 m.cpu.uart_rx_delay = 24;
             });

    boundary("UART TX inclusive deadline", 2,
             [](Machine &m)
             {
                 m.cpu.dev_register[DEV_SCR] = 0xa0;
                 m.cpu.uart_tx_delay = 25;
             });

    boundary("ADC start", 0, [](Machine &m) { m.cpu.dev_register[DEV_ADCSR] = 0x60; });
    boundary("ADC strict deadline", 2,
             [](Machine &m)
             {
                 m.cpu.dev_register[DEV_ADCSR] = 0x60;
                 m.cpu.analog_end_time = 24;
             });
    boundary("ADC cancelled", 0, [](Machine &m) { m.cpu.analog_end_time = 24; });

    boundary("timer compare IRQ", 2,
             [](Machine &m)
             {
                 TIMER_WriteTMR(m.timer, DEV_TMR_TCORA, 2);
                 TIMER_WriteTMR(m.timer, DEV_TMR_TCR, 0x41);
             });

    guard("awake", [](Machine &m) { m.cpu.sleep = 0; });
    guard("other ROM set", [](Machine &m) { MCU_SetRomset(m.cpu, Romset::MK2); });
    guard("oversampling", [](Machine &m) { m.pcm.enable_oversampling = true; });
    guard("interrupt inhibition", [](Machine &m) { m.cpu.ex_ignore = 1; });
    guard("exception", [](Machine &m) { m.cpu.exception_pending = EXCEPTION_SOURCE_TRACE; });
    guard("software trap", [](Machine &m) { m.cpu.trapa_pending.Include(1); });
    guard("masked interrupt",
          [](Machine &m)
          {
              m.cpu.sr = STATUS_INT_MASK;
              m.cpu.interrupt_pending.Include(INTERRUPT_SOURCE_UART_RX);
          });

    std::puts("SC-55 sleep boundaries and peripheral differential passed");
}
