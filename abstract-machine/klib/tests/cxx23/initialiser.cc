#include "initialiser.h"
#include <exception>
#include <klib.h>

int initialise(int &attempts, int &cleanups)
{
    // Keep the throw in another translation unit so unwinding has to reach
    // the caller's compiler-generated guard cleanup and exception handlers.
    if (++attempts == 1)
    {
        // Only the failing attempt should leave this scope during unwinding.
        struct Cleanup
        {
            int &count;
            ~Cleanup()
            {
                assert(std::uncaught_exceptions() == 1);
                ++count;
            }
        } cleanup{cleanups};

        throw Retry{};
    }

    return 23;
}
