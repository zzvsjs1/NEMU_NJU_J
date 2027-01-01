/// @file
/// @brief Single-threaded C++ ABI support for bare-metal AM programmes.

#include <am.h>
#include <klib.h>

#ifndef __ISA_NATIVE__

#if !defined(__riscv) || !defined(__PLATFORM_NEMU)
// RISC-V NEMU uses the DSO identity provided by GCC's crtbegin.o.
void *__dso_handle = &__dso_handle;
#endif

// Object destructors and atexit handlers share one registration order. A
// null destroy pointer selects the plain function, without casting between
// incompatible function pointers or using extra storage for each entry.
typedef struct
{
    void (*destroy)(void *);
    union
    {
        void *object;
        void (*handler)(void);
    };
    void *dso;
} Destructor;

// Kernels can take ownership of the entire AM heap. Registration must work
// before main and must never initialise the klib allocator behind their back.
static Destructor destructors[256];
static size_t count;

#ifdef KLIB_CXX_RUNTIME
// Neither a plain callback nor a throwing static destructor may escape
// through the C finaliser and reach a catch block around exit().
extern void klib_invoke_exit_handler(void (*handler)(void));
extern void klib_invoke_destructor(void (*destroy)(void *), void *object);

/** @brief Register a normal exit handler, reporting table exhaustion to the caller. */
int atexit(void (*handler)(void))
{
    if (count == LENGTH(destructors))
    {
        return 1;
    }

    destructors[count++] = (Destructor){.handler = handler};
    return 0;
}
#endif

/**
 * @brief Register a destructor without allocating from the guest heap.
 * @param destroy Function to invoke during finalisation.
 * @param object Argument that must remain valid until the callback runs.
 * @param dso Module handle identifying this registration.
 * @return Zero on success. Exhausting the fixed table halts the guest.
 */
int __cxa_atexit(void (*destroy)(void *), void *object, void *dso)
{
    // GCC-generated constructors ignore the return value. Fail visibly rather
    // than silently losing a destructor when a guest outgrows the table.
    panic_on(count == LENGTH(destructors), "C++ destructor table full");
    destructors[count++] = (Destructor){.destroy = destroy, .object = object, .dso = dso};
    return 0;
}

/**
 * @brief Invoke matching destructors once each in reverse registration order.
 * @param dso Select one module, or pass NULL to drain the entire table.
 */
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
#ifdef KLIB_CXX_RUNTIME
        if (entry.destroy)
        {
            klib_invoke_destructor(entry.destroy, entry.object);
        }
        else
        {
            klib_invoke_exit_handler(entry.handler);
        }
#else
        entry.destroy(entry.object);
#endif
    }
}

/**
 * @brief Begin initialisation of a function-local static in a single-threaded AM guest.
 * @param[in,out] guard Compiler-provided storage, initially zero.
 * @return One if the caller must initialise the object and then release or abort
 *         the guard, zero if construction has already completed.
 *
 * GCC tests byte zero directly. Byte one tracks an active initialiser so that
 * recursion traps before a caller can observe a partially constructed object.
 */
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

/**
 * @brief Publish a fully constructed static to GCC's inline guard check.
 * @param[in,out] guard Guard acquired before entering the initialiser.
 */
void __cxa_guard_release(uint64_t *guard)
{
    unsigned char *state = (unsigned char *)guard;
    state[1] = 0;
    __atomic_store_n(&state[0], 1, __ATOMIC_RELEASE);
}

/**
 * @brief Allow the next call to retry an initialiser that threw an exception.
 * @param[in,out] guard Acquired guard whose completion byte must stay clear.
 */
void __cxa_guard_abort(uint64_t *guard)
{
    unsigned char *state = (unsigned char *)guard;
    state[1] = 0;
}

#endif
