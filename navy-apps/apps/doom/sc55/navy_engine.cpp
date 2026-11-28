// The controller and its peripherals call each other on every H8 step.
// Compile the step loop with its callees so RV64 can inline the device checks.
#include "navy_h8.h"
#define NAVY_H8_ENGINE
#include "navy_mcu.cpp"
#undef NAVY_H8_ENGINE
#include "navy_opcodes.cpp"
#include "upstream/src/backend/mcu_interrupt.cpp"
#include "navy_sleep.cpp"
#include "navy_sc55.cpp"
#include "navy_timer.cpp"
