#include <stdint.h>

/* A stale object or an older language flag must not silently pass this probe. */
_Static_assert(__STDC_VERSION__ >= 201710L, "The guest C compiler must support C17");

#ifdef __STRICT_ANSI__
#error "The guest C compiler must retain GNU extensions"
#endif

#ifdef TEST_NAVY_NEWLIB
void check_passwd(void);
#endif

int gnu17_check(void)
{
#ifdef TEST_NAVY_NEWLIB
    check_passwd();
#endif

    /* Keep division at run time to exercise the selected compiler helpers. */
    volatile uint64_t value = UINT64_C(10000000009);
    volatile uint64_t divisor = 7;

    return value / divisor == UINT64_C(1428571429) && value % divisor == 6;
}
