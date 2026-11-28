#pragma once

#include <cstdint>

struct mcu_timer_t;

// Absolute MCU cycles. A source which is already pending has no new IRQ edge.
// UINT64_MAX means no timer can assert a new request in this configuration.
uint64_t Navy_TimerNextIRQCycle(const mcu_timer_t &timer);

// MCU-step entry point. MMIO materialises timer counters on demand.
// The upstream TIMER_Clock entry point materialises all channels.
void Navy_TimerAdvance(mcu_timer_t &timer, uint64_t cycles);
