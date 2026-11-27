/* The headless board maps RAM at 0x80000000 and its RTC at 0xa0000048.
 * Keep the page tables in the image so the exact fill counts below measure
 * only the guest loads in S mode. No stack, runtime or identity data is used. */
#define RAM 0x80000000
#define PTE(pa, flags) ((((pa) >> 12) << 10) | (flags))
#define LEAF 0xcf
#define GLOBAL 0x20
#define SATP0 ((8 << 60) | ((RAM + 0x1000) >> 12))
#ifndef ROUNDS
#define ROUNDS 1
#endif

.section .text
.globl _start
_start:
#if defined(MEGA_STREAM) || defined(GIGA_STREAM)
    /* Physical initialisation lets every 4 KiB subpage verify its own PPN. */
    li t0, RAM + 0x200000
    li t1, 0
    li t2, 512
    li t3, 4096
1:  sd t1, 0(t0)
    add t0, t0, t3
    addi t1, t1, 1
    bne t1, t2, 1b
#elif defined(SAME_SLOT)
    li t0, RAM + 0x107000
    li t1, 271
    sd t1, 0(t0)
#endif
#if defined(READ_ONLY) || defined(CLEAR_SUM)
    lla t0, check_fault
#else
    lla t0, bad
#endif
    csrw mtvec, t0
    li t0, SATP0
    csrw satp, t0
#ifdef CLEAR_SUM
    /* MPRV selects supervisor data access while M-mode can change SUM. */
    li t0, (1 << 11) | (1 << 17) | (1 << 18)
    csrs mstatus, t0
    j supervisor
#else
    li t0, 1 << 11
    csrs mstatus, t0
    lla t0, supervisor
    csrw mepc, t0
    mret
#endif

.macro check_load addr, expected
    ld t0, 0(\addr)
    li t1, \expected
    bne t0, t1, bad
.endm

.macro small_pages
    check_load s1, 61
    check_load s2, 61
    check_load s3, 61
    check_load s4, 61
.endm

supervisor:
    li s1, 0                 /* A non-x0 register holding virtual address zero. */
    li s2, 0x1000
    li s3, 0x2000            /* Global bit on a 4 KiB leaf. */
    li s4, 0xc0005000        /* Global bit inherited from a root pointer. */
    li s5, 0x3000
    li s6, SATP0
    li s7, SATP0 | (1 << 44)
#if defined(MEGA_STREAM) || defined(GIGA_STREAM)
    li s9, ROUNDS
    li s10, 4096
    li s11, 512
1:
#ifdef MEGA_STREAM
    li t2, 0x400000
#else
    li t2, 0x40200000
#endif
    li t3, 0
2:  ld t0, 0(t2)
    bne t0, t3, bad
    add t2, t2, s10
    addi t3, t3, 1
    bne t3, s11, 2b
    addi s9, s9, -1
    bnez s9, 1b
#elif defined(READ_ONLY) || defined(CLEAR_SUM)
    li s1, 0x607000
    li s2, 0x608000
    check_load s1, 71
#ifdef CLEAR_SUM
    li t0, 1 << 18
    csrc mstatus, t0
faulting:
    ld t1, 0(s2)
#else
faulting:
    sd zero, 0(s2)
#endif
    j bad
#elif defined(SAME_SLOT)
    li s1, 0x207000
    li s2, 0x307000          /* Same direct-mapped slot under both addresses. */
    check_load s1, 71
    check_load s2, 271
    check_load s1, 71
    csrw satp, s7
    check_load s2, 271
    check_load s1, 71
    li t0, RAM + 0x2008
    li t1, PTE(RAM + 0x3000, 1)
    sd t1, 0(t0)            /* Replace the superpage with a lower-level table. */
    sfence.vma s1, zero
    check_load s1, 61
#elif defined(SCOPE)
    small_pages
    sfence.vma s1, zero
    small_pages
    li s8, 1 << 40           /* Non-x0 ASID zero; upper bits are ignored. */
    sfence.vma zero, s8
    small_pages

    csrw satp, s7
    check_load s5, 61
    csrw satp, s6
    li s8, (1 << 40) | 1
    sfence.vma s2, s8        /* No entry for VA 0x1000 with ASID one. */
    check_load s2, 61
    sfence.vma s5, s8        /* Fence ASID one while ASID zero is current. */
    csrw satp, s7
    check_load s5, 61
    sfence.vma zero, zero
    check_load s5, 61
    csrw satp, s6
    small_pages
#elif defined(SUPERPAGES)
    li s1, 0x207000          /* Two distinct physical slices of a 2 MiB leaf. */
    li s2, 0x208000
    li s3, 0x4000b000        /* Two distinct physical slices of a 1 GiB leaf. */
    li s4, 0x4000c000
    .macro large_pages
        check_load s1, 71
        check_load s2, 81
        check_load s3, 111
        check_load s4, 121
    .endm
    large_pages
    li t2, 0x60000048        /* The last walked gigapage also covers the RTC. */
    lw t0, 0(t2)
    li t2, 0x220000          /* This VA names neither cached 4 KiB slice. */
    sfence.vma t2, zero
    large_pages
    li t2, 0x60000048
    sfence.vma t2, zero
    large_pages
#else
    li s9, ROUNDS
1:
    small_pages
#ifdef PAGE_FENCE
    sfence.vma s1, zero
#else
    sfence.vma zero, zero
#endif
    addi s9, s9, -1
    bnez s9, 1b
#endif
    li a0, 0
    .word 0x0000006b
.balign 4
bad:
    li a0, 1
    .word 0x0000006b

#if defined(READ_ONLY) || defined(CLEAR_SUM)
.balign 4
check_fault:
    csrr t0, mcause
#ifdef CLEAR_SUM
    li t1, 13               /* S-mode load after clearing SUM. */
#else
    li t1, 15               /* Store to a read-only superpage. */
#endif
    bne t0, t1, bad
    csrr t0, mepc
    lla t1, faulting
    bne t0, t1, bad
    csrr t0, mtval
    bne t0, s2, bad
    li s1, RAM + 0x8000
    check_load s1, 81       /* M-mode fetches and data access are physical. */
    li a0, 0
    .word 0x0000006b
#endif

.org 0x1000
    .quad PTE(RAM + 0x2000, 1)
    .quad PTE(RAM, LEAF)
    .quad PTE(RAM, LEAF)     /* Identity fetch mapping. */
    .quad PTE(RAM + 0x4000, 1 | GLOBAL)
.org 0x2000
    .quad PTE(RAM + 0x3000, 1)
    .quad PTE(RAM, LEAF)
    .quad PTE(RAM + 0x200000, LEAF)
#ifdef CLEAR_SUM
    .quad PTE(RAM, LEAF | 0x10)    /* Valid user mapping. */
#else
    .quad PTE(RAM, 0x43)           /* V, R, A only. */
#endif
.org 0x3000
    .quad PTE(RAM + 0x6000, LEAF)
    .quad PTE(RAM + 0x6000, LEAF)
    .quad PTE(RAM + 0x6000, LEAF | GLOBAL)
    .quad PTE(RAM + 0x6000, LEAF)
.org 0x3038
    .quad PTE(RAM + 0x6000, LEAF)
.org 0x4000
    .quad PTE(RAM + 0x5000, 1)
.org 0x5028
    .quad PTE(RAM + 0x6000, LEAF)
.org 0x6000
    .quad 61
.org 0x7000
    .quad 71
.org 0x8000
    .quad 81
.org 0xb000
    .quad 111
.org 0xc000
    .quad 121
