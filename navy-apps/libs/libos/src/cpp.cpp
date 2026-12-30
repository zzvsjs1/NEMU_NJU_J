#include <stdlib.h>

// Minimal ABI support for C-profile applications using C++ without libstdc++.
long __dso_handle = 0;

extern "C" void __cxa_pure_virtual()
{
    abort();
}

// Applications such as FCEUX may supply their own allocation policy.
// Keep these defaults replaceable even when libos is linked whole.
__attribute__((weak)) void *operator new(size_t size)
{
    return malloc(size);
}

__attribute__((weak)) void *operator new[](size_t size)
{
    return malloc(size);
}

__attribute__((weak)) void operator delete(void *p) noexcept
{
    free(p);
}

__attribute__((weak)) void operator delete[](void *p) noexcept
{
    free(p);
}

__attribute__((weak)) void operator delete(void *p, size_t) noexcept
{
    free(p);
}

__attribute__((weak)) void operator delete[](void *p, size_t) noexcept
{
    free(p);
}
