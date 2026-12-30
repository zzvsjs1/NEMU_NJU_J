/* Linked at the RV64 headless board's reset vector, 0x80000000. */
#define RAM       0x80000000
#define HIGH_RAM 0x180000000
#define LEAF_RWX  0xcf  /* V, R, W, X, A and D */

.section .text
.globl _start
_start:
    /* A truncated address may land on a valid instruction in low RAM.
       Only the expected exception handler can report success. */
    li a0, 1
    lla t1, fault
    csrw mtvec, t1
#ifdef DIRECT
#ifdef M_MODE_SV39
    /* M-mode instruction fetch and data access stay physical with MPRV clear. */
    li t0, (8 << 60) | ((RAM + 0x1000) >> 12)
    csrw satp, t0
#endif
    li t0, HIGH_RAM + 0x100
#else
    /* Enter S mode through an identity mapping at root index 2. Index 0
       maps VA 0x100 to the identically offset byte in the high gigapage. */
    li t0, 1 << 11
    csrs mstatus, t0
    lla t0, supervisor
    csrw mepc, t0
#ifdef HIGH_ROOT
    li t0, (8 << 60) | ((HIGH_RAM + 0x1000) >> 12)
#else
    li t0, (8 << 60) | ((RAM + 0x1000) >> 12)
#endif
    csrw satp, t0
    mret
supervisor:
    li t0, 0x100
#endif
#ifdef FETCH
    jr t0
#elif defined(STORE)
    sd zero, 0(t0)
#else
    ld t1, 0(t0)
#endif
    .word 0x0000006b

fault:
    csrr t1, mcause
    li t2, 1 /* instruction access fault */
    bne t1, t2, done
#if defined(HIGH_ROOT) || defined(HIGH_NONLEAF)
    /* A page-table read fails on the very first supervisor fetch.
       The trap value identifies the virtual instruction, not the PTE. */
    lla t2, supervisor
#elif defined(DIRECT)
    li t2, HIGH_RAM + 0x100
#else
    li t2, 0x100
#endif
    csrr t1, mepc
    bne t1, t2, done
    csrr t1, mtval
    bne t1, t2, done
    li a0, 0
done:
    .word 0x0000006b

.org 0x100
    .word 0x0000006b /* Target of an incorrectly truncated fetch. */

.org 0x1000
    .quad ((HIGH_RAM >> 12) << 10) | LEAF_RWX
    .quad 0
#ifdef HIGH_NONLEAF
    .quad (((HIGH_RAM + 0x2000) >> 12) << 10) | 1
#else
    .quad ((RAM >> 12) << 10) | LEAF_RWX
#endif

.org 0x2000
    .quad ((RAM >> 12) << 10) | LEAF_RWX
