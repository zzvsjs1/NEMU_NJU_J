#include <common.h>
#include <device/map.h>
#include <memory/paddr.h>

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include "../../../abstract-machine/am/src/platform/nemu/include/nemu.h"
#undef NEMU_PLATFORM_CONSTANTS_ONLY

#if NEMU_SC55_PREPARED
#include "../../../navy-apps/apps/doom/sc55/navy_sc55.h"
#if defined(CONFIG_ISA_riscv32) || defined(CONFIG_ISA_riscv64)
#include <isa-jit.h>
#endif
static bool opened;
#endif

static uint32_t *regs;

static bool sc55_command(uint32_t command)
{
    if (command == NEMU_SC55_CLOSE)
    {
#if NEMU_SC55_PREPARED
        navy_sc55_close();
        opened = false;
#endif
        return true;
    }

#if NEMU_SC55_PREPARED
    const uint32_t arg = regs[NEMU_SC55_ARG / 4];
    if (command == NEMU_SC55_OPEN)
    {
        // A new guest session must start from reset, even after a guest reboot.
        navy_sc55_close();
        opened = arg >= NEMU_SC55_MIN_RATE && arg <= INT32_MAX && navy_sc55_open((int)arg);
        return opened;
    }

    if (command == NEMU_SC55_STATUS && opened)
    {
        regs[NEMU_SC55_ARG / 4] = navy_sc55_pending_midi();
        return true;
    }

    const paddr_t addr = regs[NEMU_SC55_DMA / 4];
    if (!opened || arg == 0 || arg > NEMU_SC55_BLOCK_BYTES || addr % NEMU_SC55_BLOCK_BYTES != 0 || !in_pmem_range(addr, (int)arg))
        return false;

    if (command == NEMU_SC55_MIDI)
        return navy_sc55_queue_midi(guest_to_host(addr), (int)arg);

    if (command == NEMU_SC55_RENDER && arg % NEMU_SC55_FRAME_BYTES == 0)
    {
        _Static_assert(sizeof(short) * 2 == NEMU_SC55_FRAME_BYTES, "SC-55 requires signed 16-bit stereo");
        navy_sc55_render((short *)guest_to_host(addr), (int)(arg / NEMU_SC55_FRAME_BYTES));

#if defined(CONFIG_ISA_riscv32) || defined(CONFIG_ISA_riscv64)
        // DMA bypasses paddr_write(), including its translated-code invalidation.
        if (unlikely(isa_jit_invalidation_active))
            isa_jit_invalidate_paddr(addr, (int)arg);
#endif

        return true;
    }
#endif
    return false;
}

static void sc55_io_handler(uint32_t offset, int len, bool is_write)
{
    if (len != 4 || offset % 4 != 0 || (is_write && offset == NEMU_SC55_OK))
        regs[NEMU_SC55_OK / 4] = 0;
    else if (is_write && offset == NEMU_SC55_CMD)
        regs[NEMU_SC55_OK / 4] = sc55_command(regs[NEMU_SC55_CMD / 4]);
}

void init_sc55(void)
{
    regs = (uint32_t *)new_space(NEMU_SC55_MMIO_SIZE);
    memset(regs, 0, NEMU_SC55_MMIO_SIZE);
    add_mmio_map("sc55", SC55_ADDR, regs, NEMU_SC55_MMIO_SIZE, sc55_io_handler);
}
