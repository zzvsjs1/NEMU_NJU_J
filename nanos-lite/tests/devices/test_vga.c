#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Run the production MMIO handler with a deliberately small address space.
 * One translated page aliases the first physical page. The following two
 * virtual pages deny reads and writes respectively. */
#define __COMMON_H__
#define __DEVICE_MAP_H__
#define __ISA_H__
#define __MEMORY_PADDR_H__
#define __UTILS_H__
#define CONFIG_TARGET_AM 1
#define CONFIG_HAS_PORT_IO 1
#define CONFIG_MBASE 0x1000u
#define CONFIG_MSIZE 0x3000u
#define MUXDEF(option, yes, no) (no)
#define IFDEF(option, code)
#define Assert(condition, ...) assert(condition)
#define new_space(bytes) calloc(1, bytes)
#define add_pio_map(name, addr, space, bytes, handler) ((void)handler)
#define add_mmio_map(name, addr, space, bytes, handler) ((void)handler)

typedef uint32_t vaddr_t;
typedef uint32_t paddr_t;

enum
{
    MMU_DIRECT,
    MMU_TRANSLATE,
    MEM_TYPE_READ,
    MEM_TYPE_WRITE,
    MEM_RET_OK = 0
};

static uint8_t memory[CONFIG_MSIZE];
static unsigned writes;
static paddr_t written_address;
static size_t written_length;

static int isa_mmu_check(vaddr_t address, size_t bytes, int operation)
{
    (void)bytes;
    (void)operation;
    return address >= 0x9000 ? MMU_TRANSLATE : MMU_DIRECT;
}

static paddr_t isa_mmu_translate(vaddr_t address, size_t bytes, int operation)
{
    (void)bytes;
    const unsigned page = address >> 12;
    if (page == 9 || (page == 10 && operation == MEM_TYPE_WRITE) || (page == 11 && operation == MEM_TYPE_READ))
        return CONFIG_MBASE;

    return 1;
}

static bool in_pmem(paddr_t address)
{
    return address >= CONFIG_MBASE && address < CONFIG_MBASE + CONFIG_MSIZE;
}

static uint8_t *guest_to_host(paddr_t address)
{
    assert(in_pmem(address));
    return memory + (address - CONFIG_MBASE);
}

static void paddr_written(paddr_t address, size_t length)
{
    ++writes;
    written_address = address;
    written_length = length;
}

#include "../../../nemu/src/device/vga.c"

static bool submit(vaddr_t source, vaddr_t destination, uint32_t length)
{
    vgactl_port_base[NEMU_VGACTL_BLIT_SRC] = source;
    vgactl_port_base[NEMU_VGACTL_BLIT_POS] = destination;
    vgactl_port_base[NEMU_VGACTL_BLIT_SIZE] = length;
    vgactl_port_base[NEMU_VGACTL_BLIT_CMD] = NEMU_VGACTL_BLIT_CMD_BACKING;
    vgactl_io_handler(NEMU_VGACTL_BLIT_CMD * sizeof(uint32_t), sizeof(uint32_t), true);
    return vgactl_port_base[NEMU_VGACTL_BLIT_CMD] == NEMU_VGACTL_BLIT_BACKING_DONE;
}

int main(void)
{
    init_vga();
    for (unsigned i = 0; i < VGA_PAGE_SIZE; ++i)
        memory[i] = (uint8_t)(i + 1);

    assert(submit(0x9000, 0x2000, VGA_PAGE_SIZE));
    assert(!memcmp(memory, memory + VGA_PAGE_SIZE, VGA_PAGE_SIZE));
    assert(writes == 1 && written_address == 0x2000 && written_length == VGA_PAGE_SIZE);
    assert(!vmem_dirty && vgactl_port_base[NEMU_VGACTL_SYNC] == 0);
    assert(!memcmp(vmem, (uint8_t[16]){0}, 16));

    /* Overlap can occur through aliases. Even identical stores must notify
     * the physical-memory hooks that invalidate translations and reservations. */
    assert(submit(0x9000, 0x1004, 16));
    assert(!memcmp(memory + 4, memory + VGA_PAGE_SIZE, 16));
    assert(submit(0x1004, 0x9004, 16));
    assert(writes == 3 && written_address == 0x1004 && written_length == 16);
    assert(submit(0x1ffe, 0x3ffe, 2));

    uint8_t previous[sizeof(memory)];
    memcpy(previous, memory, sizeof(memory));
    assert(!submit(0x1000, 0x2000, 0));
    assert(!submit(0x1000, 0x2000, VGA_PAGE_SIZE + 1));
    assert(!submit(0x1ffe, 0x2000, 3));
    assert(!submit(0x1000, 0x3ffe, 3));
    assert(!submit(0x4000, 0x2000, 4));
    assert(!submit(0x1000, 0x4000, 4));
    assert(!submit(0xa000, 0x2000, 4));
    assert(!submit(0x1000, 0xb000, 4));
    assert(writes == 4 && !memcmp(previous, memory, sizeof(memory)) && !vmem_dirty);

    free(vgactl_port_base);
    free(vmem);
    puts("VGA backing transfer bounds, permissions and invalidation passed");
}
