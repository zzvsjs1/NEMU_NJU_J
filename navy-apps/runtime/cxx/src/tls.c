#include <stdlib.h>

typedef struct Destructor
{
    void (*destroy)(void *);
    void *object;
    struct Destructor *next;
} Destructor;

static _Thread_local Destructor *pending;

/* The bare-metal libsupc++ fallback registers an ordinary atexit callback.
 * That can run after user callbacks registered later. Keep C++ TLS in its
 * own per-thread stack and drain it before either kind of exit callback. */
int __cxa_thread_atexit(void (*destroy)(void *), void *object, void *dso)
{
    /* Navy executables are statically linked, so a DSO cannot unload. */
    (void)dso;
    Destructor *entry = malloc(sizeof(*entry));
    if (!entry)
    {
        return -1;
    }

    *entry = (Destructor){destroy, object, pending};
    pending = entry;
    return 0;
}

void navy_cxx_thread_exit(void)
{
    while (pending)
    {
        /* Pop before the callback. A destructor may initialise another
         * thread-local object and register its destructor on this stack. */
        Destructor *entry = pending;
        pending = entry->next;
        entry->destroy(entry->object);
        free(entry);
    }
}

_Noreturn void __real_exit(int status);

_Noreturn void __wrap_exit(int status)
{
    navy_cxx_thread_exit();
    __real_exit(status);
}
