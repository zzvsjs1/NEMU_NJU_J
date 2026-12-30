#include <stdint.h>

uint64_t __real_get_real_time_us(void);

/* Keep calendar time ticking during timed waits. A fixed date would hide
 * errors in the conversion between realtime and monotonic deadlines. */
uint64_t __wrap_get_real_time_us(void)
{
    return __real_get_real_time_us() + UINT64_C(20) * 365 * 86400 * 1000000;
}
