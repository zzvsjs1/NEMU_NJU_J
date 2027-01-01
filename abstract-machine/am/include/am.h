/// @file
/// @brief Abstract Machine interfaces for platform services, events and user contexts.

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include ARCH_H // this macro is defined in $CFLAGS
                // examples: "arch/x86-qemu.h", "arch/native.h", ...

// Memory protection flags
#define MMAP_NONE 0x00000000  // no access
#define MMAP_READ 0x00000001  // can read
#define MMAP_WRITE 0x00000002 // can write

// Memory area for [@start, @end)
typedef struct
{
    void *start, *end;
} Area;

// Arch-dependent processor context
typedef struct Context Context;

/// The meaning of ref depends on the event. On RISC-V, EVENT_SYSCALL
/// records the address of the ECALL so a blocked call can be retried.
typedef struct
{
    enum
    {
        EVENT_NULL = 0,
        EVENT_YIELD,
        EVENT_SYSCALL,
        EVENT_PAGEFAULT,
        EVENT_ERROR,
        EVENT_IRQ_TIMER,
        EVENT_IRQ_IODEV,
    } event;

    uintptr_t cause, ref;
    const char *msg;
} Event;

// A protected address space with user memory @area
// and arch-dependent @ptr
typedef struct
{
    int pgsize;
    Area area;
    void *ptr;
} AddrSpace;

#ifdef __cplusplus
extern "C"
{
#endif

    // ----------------------- TRM: Turing Machine -----------------------
    extern Area heap;
    void putch(char ch);

    /**
     * @brief Write a binary span to the console, even before ioe_init().
     * @param data Buffer that remains readable until the call returns.
     * @param size Number of bytes to send, including any embedded zeroes.
     * @return Number of bytes accepted synchronously, possibly less than size.
     */
#if defined(__PLATFORM_NEMU)
    size_t putbuf(const void *data, size_t size);
#else
    static inline size_t putbuf(const void *data, size_t size)
    {
        const char *bytes = (const char *)data;
        for (size_t i = 0; i < size; ++i)
            putch(bytes[i]);

        return size;
    }
#endif
    void halt(int code) __attribute__((__noreturn__));

    // -------------------- IOE: Input/Output Devices --------------------
    bool ioe_init(void);
    void ioe_read(int reg, void *buf);
    void ioe_write(int reg, void *buf);
#include "amdev.h"

    // ---------- CTE: Interrupt Handling and Context Switching ----------
    bool cte_init(Context *(*handler)(Event ev, Context *ctx));
    void yield(void);
    bool ienabled(void);
    void iset(bool enable);
    Context *kcontext(Area kstack, void (*entry)(void *), void *arg);

    // ----------------------- VME: Virtual Memory -----------------------
    bool vme_init(void *(*pgalloc)(int), void (*pgfree)(void *));
    void protect(AddrSpace *as);
    void unprotect(AddrSpace *as);
    void map(AddrSpace *as, void *vaddr, void *paddr, int prot);
    Context *ucontext(AddrSpace *as, Area kstack, void *entry);

    /**
     * @brief Prepare a worker in the caller's address space.
     * @param[in,out] ctx New user context with the worker entry point already installed.
     * @param parent Calling thread's saved context.
     * @param top Upper end of the worker's user stack.
     * @param arg Single argument passed to the runtime entry point.
     * @note The worker must terminate through the runtime.
     */
    void ucontext_thread(Context *ctx, const Context *parent, uintptr_t top, uintptr_t arg);

    /** @brief Set the user TLS base to restore when the supplied context resumes. */
    void am_switch_tls(Context *ctx, uintptr_t base);

    // ---------------------- MPE: Multi-Processing ----------------------
    bool mpe_init(void (*entry)());
    int cpu_count(void);
    int cpu_current(void);
    int atomic_xchg(int *addr, int newval);

#ifdef __cplusplus
}
#endif
