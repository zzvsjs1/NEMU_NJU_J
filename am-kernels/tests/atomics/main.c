#include "atomics.h"
#include <klib.h>

#if defined(__riscv_e) && !defined(__riscv_atomic)
#define RV32E_WITHOUT_A
static volatile unsigned illegal_count;

static Context *handle_event(Event event, Context *context)
{
    if (event.event == EVENT_ERROR)
    {
        check(context->mcause == 2);
        illegal_count++;
        context->mepc += 4;
        return context;
    }

    check(event.event == EVENT_IRQ_TIMER);
    return context;
}
#else
#define NEMU_PLATFORM_CONSTANTS_ONLY
#include <nemu.h>

/* The AM trap handler accesses both kernel and user memory while translating
 * data. Use AM's own kernel mappings so a fault can reach the C handler. */
static void *allocate_pages(int size)
{
    static uintptr_t next;
    if (!next)
        next = ROUNDUP((uintptr_t)heap.start, 4096);

    void *ptr = (void *)next;
    next += size;
    check(next <= (uintptr_t)heap.end);
    return memset(ptr, 0, size);
}

void prepare_address_space(AddrSpace *as)
{
    check(vme_init(allocate_pages, NULL));
    protect(as);
}

/* Both kernel contexts are runnable for at least four timer switches. The
 * interrupt handler alternates contexts as they update a shared counter.
 * Only the final hand-off uses an explicit yield. */
static Context *saved[2];
static unsigned char peer_stack[16384] __attribute__((aligned(16)));
static volatile unsigned running, switches;
static volatile bool preempt, peer_finished;
static volatile unsigned total, additions[2];

static Context *handle_event(Event event, Context *context)
{
    if (event.event == EVENT_IRQ_TIMER)
    {
        if (!preempt || peer_finished)
            return context;

        switches++;
    }
    else if (event.event != EVENT_YIELD)
    {
        handle_fault(event, context);
        return context;
    }

    saved[running] = context;
    running ^= 1;
    check(saved[running] != NULL);
    return saved[running];
}

static void add_until_preempted(unsigned id)
{
    do
    {
        for (unsigned i = 0; i < 128; ++i)
            __atomic_fetch_add(&total, 1u, __ATOMIC_RELAXED);

        additions[id] += 128;
    } while (switches < 4);
}

static void peer(void *arg)
{
    if (preempt)
        add_until_preempted(1);

    iset(false);
    peer_finished = true;
    yield();
    panic("resumed a finished context");
}

static void prepare_peer(void)
{
    peer_finished = false;
    saved[1] = kcontext(RANGE(peer_stack, peer_stack + sizeof(peer_stack)), peer, NULL);
    check(saved[1] != NULL);
}

static void check_preemption(void)
{
    prepare_peer();
    preempt = true;
    iset(true);
    add_until_preempted(0);
    while (!peer_finished)
    {
    }

    iset(false);
    preempt = false;
    check(switches >= 4 && additions[0] && additions[1]);
    check(total == additions[0] + additions[1]);
    putstr("ATOMIC PREEMPT OK\n");
}

static void check_compiler_atomics(void)
{
    volatile unsigned value = 10;
    check(__atomic_exchange_n(&value, 3u, __ATOMIC_SEQ_CST) == 10);
    check(__atomic_fetch_add(&value, 7u, __ATOMIC_ACQ_REL) == 3);
    unsigned expected = 10;
    check(__atomic_compare_exchange_n(&value, &expected, 13u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    check(!__atomic_compare_exchange_n(&value, &expected, 17u, false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
    check(expected == 13 && value == 13);
    putstr("ATOMIC COMPILER OK\n");
}

static void check_capture_dma(void)
{
    /* Capture writes one translated page at a time. Reserve a word in the
     * last chunk and use the adjacent pixel to prove the copy reached it. */
    const AM_GPU_CONFIG_T display = io_read(AM_GPU_CONFIG);
    check(display.present && display.width >= 2 && display.height > 0);
    const size_t count = (size_t)display.width * display.height;
    check(count <= ((uintptr_t)heap.end - (uintptr_t)heap.start) / sizeof(unsigned));
    volatile unsigned *const frame = heap.start;
    volatile unsigned *const target = frame + count - 2;
    unsigned pixels[2] = {0x13579b, 0x2468ac};
    io_write(AM_GPU_FBDRAW, display.width - 2, display.height - 1, pixels, 2, 1, false);
    target[0] = pixels[0];
    target[1] = 0;

    volatile uint32_t *const control = (volatile uint32_t *)(uintptr_t)VGACTL_ADDR;
    control[NEMU_VGACTL_CAPTURE_DST] = (uintptr_t)frame;
    load_reserved(target);
    control[NEMU_VGACTL_CAPTURE_CMD] = NEMU_VGACTL_CAPTURE_CMD_COPY;
    check(target[0] == pixels[0] && target[1] == pixels[1]);
    check(!store_conditional(target, 19) && target[0] == pixels[0]);
}

void check_reservations(void)
{
    static unsigned sector[128] __attribute__((aligned(512)));
    volatile unsigned *const target = &sector[64];
    *target = 11;
    check(!store_conditional(target, 1));
    check(load_reserved(target) == 11);
    check(store_conditional(target, 12) && *target == 12);
    check(!store_conditional(target, 13));

    /* A second reservation replaces the first. A failed, mismatched SC
     * consumes the replacement too. A disjoint store is harmless. */
    load_reserved(target);
    load_reserved(target + 1);
    check(!store_conditional(target, 13));
    check(!store_conditional(target + 1, 13));
    load_reserved(target);
    target[1] = 14;
    check(store_conditional(target, 15));

    volatile uint8_t *byte = (volatile uint8_t *)target + 2;
    load_reserved(target);
    *byte = 0x7f;
    *byte = 0;
    check(!store_conditional(target, 16) && *target == 15);
    load_reserved(target);
    *target = 15;
    check(!store_conditional(target, 16) && *target == 15);
    putstr("ATOMIC ABA OK\n");

    prepare_peer();
    load_reserved(target);
    yield();
    check(peer_finished && running == 0);
    check(!store_conditional(target, 17) && *target == 15);
    putstr("ATOMIC SWITCH OK\n");

    /* Disk sector 0 contains a marker followed by zeros. DMA overwrites
     * the reserved word with identical bits, so comparing values would fail
     * to detect this interference. The marker proves the device ran. */
    check(io_read(AM_DISK_CONFIG).present);
    *target = 0;
    sector[0] = 0;
    load_reserved(target);
    io_write(AM_DISK_BLKIO, false, sector, 0, 1);
    check(sector[0] == 0x11223344u && *target == 0);
    check(!store_conditional(target, 18) && *target == 0);
    check_capture_dma();
    putstr("ATOMIC DMA OK\n");
}
#endif

int main(void)
{
    check(cte_init(handle_event));
#ifndef RV32E_WITHOUT_A
    check(ioe_init());
#endif

    int value = -1;
    iset(false);
    check(atomic_xchg(&value, 7) == -1 && value == 7 && !ienabled());
    iset(true);
    check(atomic_xchg(&value, 9) == 7 && value == 9 && ienabled());
    iset(false);
    putstr("ATOMIC EXCHANGE OK\n");

#ifdef __riscv_e
    uintptr_t misa;
    asm volatile("csrr %0, misa" : "=r"(misa));
    check((misa & (1u << ('E' - 'A'))) && !(misa & (1u << ('I' - 'A'))));
#endif

#ifdef RV32E_WITHOUT_A
    check(!(misa & 1));
    asm volatile(".word 0x0000202f" : : : "memory"); // AMOADD.W zero, zero, (zero).
    check(illegal_count == 1);
#else
    check_compiler_atomics();
    check_instructions();
    check_preemption();
#endif

    putstr("ATOMIC COMPLETE\n");
    return 0;
}
