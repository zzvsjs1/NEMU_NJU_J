// The unity build also adapts H8 instruction fetches on the gated MCU.
#ifdef NAVY_H8_ENGINE
#include "generated/mcu_h8.cpp"
#else
#include "generated/mcu_gated.cpp"
#endif
