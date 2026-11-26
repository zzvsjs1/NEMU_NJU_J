#include "trap.h"

#if defined(__riscv) && __riscv_xlen == 64

#include <stdint.h>

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include <nemu.h>

typedef uintptr_t site_fn(uintptr_t addr, uintptr_t value);
extern site_fn cold_vga_lwu, cold_vga_sw;
extern void cold_vga_trap(void);

/* Written by the trap handler in mcause, mtval, mepc order. */
volatile uintptr_t cold_vga_fault[3];

asm(".pushsection .text\n"
    ".option push\n"
    ".option norvc\n"
    ".balign 4\n"
    ".globl cold_vga_lwu, cold_vga_sw, cold_vga_trap\n"
    "cold_vga_lwu:\n"
    "  lwu a0, 0(a0)\n"
    "  ret\n"
    "cold_vga_sw:\n"
    "  sw a1, 0(a0)\n"
    "  ret\n"
    "cold_vga_trap:\n"
    "  la t0, cold_vga_fault\n"
    "  csrr t1, mcause\n"
    "  sd t1, 0(t0)\n"
    "  csrr t1, mtval\n"
    "  sd t1, 8(t0)\n"
    "  csrr t1, mepc\n"
    "  sd t1, 16(t0)\n"
    "  addi t1, t1, 4\n"
    "  csrw mepc, t1\n"
    "  mret\n"
    ".option pop\n"
    ".popsection\n");

/* t0 and t1 are caller-saved. Both probe sites use only a0, a1 and ra. */
static uintptr_t probe(site_fn *site, uintptr_t addr, uint32_t value)
{
    uintptr_t saved_mtvec;
    cold_vga_fault[0] = ~(uintptr_t)0;
    asm volatile("csrrw %0, mtvec, %1"
                 : "=r"(saved_mtvec) : "r"((uintptr_t)cold_vga_trap) : "memory");
    uintptr_t result = site(addr, value);
    asm volatile("csrw mtvec, %0" : : "r"(saved_mtvec) : "memory");
    return result;
}

static void check_fault(uintptr_t cause, uintptr_t bad, site_fn *site)
{
    check(cold_vga_fault[0] == cause);
    check(cold_vga_fault[1] == bad);
    check(cold_vga_fault[2] == (uintptr_t)site);
}

static void test_cold_vga_misalignment(void)
{
    const uintptr_t base = VGACTL_ADDR + NEMU_VGACTL_BLIT_SRC * sizeof(uint32_t);
    const uintptr_t bad = base + 1u;
    volatile uint32_t *src = (volatile uint32_t *)base;
    volatile uint32_t *pos = (volatile uint32_t *)(VGACTL_ADDR + NEMU_VGACTL_BLIT_POS * sizeof(uint32_t));
    const uint32_t original = 0xa5c36e91u, neighbour = 0x789abcdeu, update = 0x13243546u;

    /* A four-byte access at SRC+1 overlaps three SRC bytes and one POS byte. */
    *src = original;
    *pos = neighbour;
    asm volatile("fence.i" : : : "memory");
    uintptr_t result = probe(cold_vga_lwu, bad, 0);
    check_fault(4, bad, cold_vga_lwu);
    check(result == bad); /* The faulting LWU left rd (also rs1) intact. */

    result = probe(cold_vga_lwu, base, 0);
    check(cold_vga_fault[0] == ~(uintptr_t)0);
    check(result == (uintptr_t)original);

    asm volatile("fence.i" : : : "memory");
    (void)probe(cold_vga_sw, bad, update);
    check_fault(6, bad, cold_vga_sw);
    check(*src == original);
    check(*pos == neighbour);

    (void)probe(cold_vga_sw, base, update);
    check(cold_vga_fault[0] == ~(uintptr_t)0);
    check(*src == update);
    check(*pos == neighbour);
}

#endif

int main(void)
{
#if defined(__riscv) && __riscv_xlen == 64
    test_cold_vga_misalignment();
#endif
    return 0;
}
