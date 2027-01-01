/// @file
/// @brief Exit handlers for single-threaded RISC-V AM guests.

#include <cstdlib>
#include <am.h>
#include <klib-macros.h>

namespace
{
using Handler = void (*)();

// Quick exit has an independent registration limit and never visits the
// normal destructor stack. Keep registration usable before heap setup.
Handler quick_handlers[32];
size_t quick_count;
}

// Both exit paths must call std::terminate if a handler lets an exception
// escape. The normal registry is written in C and needs this C++ boundary.
extern "C" void klib_invoke_exit_handler(Handler handler) noexcept
{
    handler();
}

extern "C" void klib_invoke_destructor(void (*destroy)(void *), void *object) noexcept
{
    destroy(object);
}

extern "C" int at_quick_exit(Handler handler) noexcept
{
    if (quick_count == LENGTH(quick_handlers))
    {
        return 1;
    }

    quick_handlers[quick_count++] = handler;
    return 0;
}

extern "C" [[noreturn]] void quick_exit(int status) noexcept
{
    while (quick_count)
    {
        quick_handlers[--quick_count]();
    }

    std::_Exit(status);
}

extern "C" [[noreturn]] void _Exit(int status) noexcept
{
    halt(status);
}
