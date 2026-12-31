#pragma once

#include <am.h>
#include <klib-macros.h>

#define check(condition) panic_on(!(condition), #condition)

void prepare_address_space(AddrSpace *as);
void check_instructions(void);
void handle_fault(Event event, Context *context);
void check_reservations(void);
uintptr_t load_reserved(volatile unsigned *ptr);
bool store_conditional(volatile unsigned *ptr, unsigned value);
