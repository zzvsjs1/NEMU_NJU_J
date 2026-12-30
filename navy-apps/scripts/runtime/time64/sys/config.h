#ifndef NAVY_TIME64_SYS_CONFIG_H
#define NAVY_TIME64_SYS_CONFIG_H

/* The pinned Newlib configuration forces long even on ILP32. Undo that
 * selection before sys/_types.h chooses its built-in 64-bit time_t.
 * Include the original configuration at its normal point so each source
 * can still set feature test macros before including system headers. */
#include_next <sys/config.h>
#undef _USE_LONG_TIME_T

#endif
