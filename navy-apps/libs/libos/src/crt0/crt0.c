#include <stdint.h>
#include <stdlib.h>
#include "../pthread/internal.h"

int main(int argc, char *argv[], char *envp[]);
void __libc_init_array(void);
#ifdef __NAVY_CXX_RUNTIME__
void __libc_fini_array(void);
#endif
extern char **environ;

void call_main(uintptr_t *args)
{
    // Fallback empty vectors if args is not provided
    static char *empty[] = {NULL};

    int argc = 0;
    char **argv = empty;
    char **envp = empty;

    if (args != NULL)
    {
        // args points to the word "argc" on the initial user stack
        argc = (int)args[0];

        // argv starts right after argc
        argv = (char **)&args[1];

        /* The loader supplies a terminator even for an empty environment. */
        envp = argv + argc + 1;
    }

    // Export envp for getenv() and related libc functions
    environ = envp;

    navy_init_stdio();

#ifdef __NAVY_CXX_RUNTIME__
    // Register before constructing objects so their destructors run first.
    // The matching CRT then releases registered exception-frame metadata.
    if (atexit(__libc_fini_array) != 0)
    {
        abort();
    }
#endif

    // Init C++ global constructors, and other runtime init hooks
    __libc_init_array();

    // Transfer control to user main()
    exit(main(argc, argv, envp));
}
