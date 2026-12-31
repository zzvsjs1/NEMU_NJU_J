#include "initialiser.h"
#include <exception>
#include <klib.h>

// Keep the throw in another translation unit so unwinding has to reach
// the caller's compiler-generated guard cleanup and exception handlers.
int initialise(int &attempts, int &cleanups)
{
    if (++attempts == 1)
    {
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
