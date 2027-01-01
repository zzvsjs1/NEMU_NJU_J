#include <am.h>
#include <klib.h>
#include <klib-macros.h>

#if !defined(__ISA_NATIVE__) || defined(__NATIVE_USE_KLIB__)
static unsigned long int next = 1;

int rand(void)
{
    // RAND_MAX assumed to be 32767
    next = next * 1103515245 + 12345;
    return (unsigned int)(next / 65536) % 32768;
}

void srand(unsigned int seed)
{
    next = seed;
}

int abs(int x)
{
    return x < 0 ? -x : x;
}

static int digit_value(int ch)
{
    if (ch >= '0' && ch <= '9')
    {
        return ch - '0';
    }

    if (ch >= 'a' && ch <= 'z')
    {
        return ch - 'a' + 10;
    }

    if (ch >= 'A' && ch <= 'Z')
    {
        return ch - 'A' + 10;
    }

    return -1;
}

static unsigned long long strtoull_core(const char *nptr, char **endptr, int base, int *negative)
{
    const char *p = nptr;
    unsigned long long value = 0;
    int any = 0;

    while (isspace(*p))
    {
        p++;
    }

    *negative = 0;
    if (*p == '+' || *p == '-')
    {
        *negative = (*p == '-');
        p++;
    }

    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
    {
        base = 16;
        p += 2;
    }
    else if (base == 0)
    {
        base = (p[0] == '0') ? 8 : 10;
    }

    if (base < 2 || base > 36)
    {
        if (endptr)
        {
            *endptr = (char *)nptr;
        }

        return 0;
    }

    while (*p)
    {
        int digit = digit_value(*p);

        if (digit < 0 || digit >= base)
        {
            break;
        }

        value = value * (unsigned)base + (unsigned)digit;
        p++;
        any = 1;
    }

    if (endptr)
    {
        *endptr = (char *)(any ? p : nptr);
    }

    return value;
}

long strtol(const char *nptr, char **endptr, int base)
{
    int negative;
    unsigned long long value = strtoull_core(nptr, endptr, base, &negative);
    return negative ? (long)(0ul - (unsigned long)value) : (long)value;
}

unsigned long strtoul(const char *nptr, char **endptr, int base)
{
    int negative;
    unsigned long long value = strtoull_core(nptr, endptr, base, &negative);
    return negative ? (0ul - (unsigned long)value) : (unsigned long)value;
}

long long strtoll(const char *nptr, char **endptr, int base)
{
    int negative;
    unsigned long long value = strtoull_core(nptr, endptr, base, &negative);
    return negative ? (long long)(0ull - value) : (long long)value;
}

unsigned long long strtoull(const char *nptr, char **endptr, int base)
{
    int negative;
    unsigned long long value = strtoull_core(nptr, endptr, base, &negative);
    return negative ? (0ull - value) : value;
}

int atoi(const char *nptr)
{
    // Keep atoi() in lock-step with strtol(): the conversion must skip all C
    // whitespace and accept an optional sign, not only a literal space followed
    // by unsigned decimal digits.
    return (int)strtol(nptr, NULL, 10);
}

#if defined(__riscv) && defined(__PLATFORM_NEMU)
/**
 * @brief Halt from GCC's freestanding terminate handler without re-entering destructors.
 */
__attribute__((noreturn)) void abort(void)
{
    panic("abort");
}
#endif

void exit(int status)
{
#if defined(__riscv) && defined(__PLATFORM_NEMU)
    // A weak reference keeps the destructor table out of C-only images.
    extern void __cxa_finalize(void *) __attribute__((weak));
    extern void (*__fini_array_start[])(void), (*__fini_array_end[])(void);
    if (__cxa_finalize)
    {
        __cxa_finalize(NULL);
    }

    // Keep the CRT's unwind support available to object destructors before
    // walking the linker's finalisation array in reverse priority order.
    for (void (**end)(void) = __fini_array_end; end != __fini_array_start;)
    {
        (*--end)();
    }
#endif

    halt(status);
}

#endif
