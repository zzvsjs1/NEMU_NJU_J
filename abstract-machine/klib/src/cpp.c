#include <am.h>
#include <klib.h>

#ifndef __ISA_NATIVE__

#if !defined(__riscv) || !defined(__PLATFORM_NEMU)
// RISC-V NEMU uses the DSO identity provided by GCC's crtbegin.o.
void *__dso_handle = &__dso_handle;
#endif

typedef struct
{
    void (*destroy)(void *);
    void *object;
    void *dso;
} Destructor;

// Kernels can take ownership of the entire AM heap. Registration must work
// before main and must never initialise the klib allocator behind their back.
static Destructor destructors[256];
static size_t count;

int __cxa_atexit(void (*destroy)(void *), void *object, void *dso)
{
    // GCC-generated constructors ignore the return value. Fail visibly rather
    // than silently losing a destructor when a guest outgrows the table.
    panic_on(count == LENGTH(destructors), "C++ destructor table full");
    destructors[count++] = (Destructor){destroy, object, dso};
    return 0;
}

void __cxa_finalize(void *dso)
{
    while (count)
    {
        size_t end = count;
        while (end && dso && destructors[end - 1].dso != dso)
        {
            --end;
        }

        if (!end)
        {
            return;
        }

        // Remove the entry before invoking user code. A callback may register
        // another destructor or call finalize again. Normal exit just pops.
        Destructor entry = destructors[end - 1];
        if (end != count)
        {
            memmove(&destructors[end - 1], &destructors[end], (count - end) * sizeof(entry));
        }

        --count;
        entry.destroy(entry.object);
    }
}

// AM's single-threaded ABI uses the first byte for GCC's fast path. Keep
// construction in progress separate so a recursive call cannot see a
// partially constructed object. No atomic read-modify-write is needed.
int __cxa_guard_acquire(uint64_t *guard)
{
    unsigned char *state = (unsigned char *)guard;
    if (__atomic_load_n(&state[0], __ATOMIC_ACQUIRE))
    {
        return 0;
    }

    panic_on(state[1], "recursive local static initialisation");
    state[1] = 1;
    return 1;
}

void __cxa_guard_release(uint64_t *guard)
{
    unsigned char *state = (unsigned char *)guard;
    state[1] = 0;
    __atomic_store_n(&state[0], 1, __ATOMIC_RELEASE);
}

void __cxa_guard_abort(uint64_t *guard)
{
    unsigned char *state = (unsigned char *)guard;
    state[1] = 0;
}

#endif
