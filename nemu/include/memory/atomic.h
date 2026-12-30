#ifndef __MEMORY_ATOMIC_H__
#define __MEMORY_ATOMIC_H__

#include <common.h>

/* RISC-V checks natural alignment before translation. A word or doubleword
 * therefore fits on a single page, even at the end of an address space. */
typedef struct
{
    paddr_t addr;
    int len;
} AtomicAddress;

typedef enum
{
    ATOMIC_OK,
    ATOMIC_PAGE_FAULT,
    ATOMIC_ACCESS_FAULT,
} AtomicStatus;

typedef enum
{
    ATOMIC_LOAD,
    ATOMIC_EXCHANGE,
    ATOMIC_COMPARE_EXCHANGE,
    ATOMIC_ADD,
    ATOMIC_AND,
    ATOMIC_OR,
    ATOMIC_XOR,
    ATOMIC_MIN,
    ATOMIC_MAX,
    ATOMIC_MINU,
    ATOMIC_MAXU,
} AtomicOp;

AtomicStatus atomic_resolve(vaddr_t addr, int len, bool write, AtomicAddress *access);
uint64_t pmem_atomic(const AtomicAddress *access, AtomicOp op, uint64_t operand, uint64_t expected);
uint64_t pmem_load_reserved(const AtomicAddress *access);
bool pmem_store_conditional(const AtomicAddress *access, uint64_t value);
bool pmem_has_reservation(void);
void pmem_invalidate_reservation(paddr_t addr, size_t len);
void pmem_clear_reservation(void);
void pmem_atomic_stats(void);

#endif
