#include <common.h>
#include <device/map.h>
#include <memory/paddr.h>

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include "../../../abstract-machine/am/src/platform/nemu/include/nemu.h"
#undef NEMU_PLATFORM_CONSTANTS_ONLY

#if (NEMU_SC55_PREPARED || NEMU_SCEMU_PREPARED) && (defined(CONFIG_ISA_riscv32) || defined(CONFIG_ISA_riscv64))
#include <isa-jit.h>
#endif
#if NEMU_SC55_PREPARED
#include "../../../navy-apps/apps/doom/sc55/navy_sc55.h"
#endif
#if NEMU_SCEMU_PREPARED
#include "scemu.h"
#endif

typedef struct
{
    uint32_t *regs;
    bool open;
} Synth;

static Synth synths[NEMU_SYNTH_COUNT];

static bool run_command(unsigned model, uint32_t command, uint32_t *arg, void *data)
{
    if (model == NEMU_SYNTH_SC55)
    {
#if NEMU_SC55_PREPARED
        switch (command)
        {
        case NEMU_SYNTH_OPEN:
            // Even a same-rate open after a guest reboot needs a fresh UART.
            navy_sc55_close();
            return *arg >= NEMU_SYNTH_MIN_RATE && *arg <= INT32_MAX && navy_sc55_open((int)*arg);
        case NEMU_SYNTH_CLOSE:
            navy_sc55_close();
            return true;
        case NEMU_SYNTH_STATUS:
            *arg = navy_sc55_pending_midi();
            return true;
        case NEMU_SYNTH_MIDI:
            return navy_sc55_queue_midi(data, (int)*arg);
        case NEMU_SYNTH_RENDER:
            navy_sc55_render(data, (int)(*arg / NEMU_SYNTH_FRAME_BYTES));
            return true;
        }
#endif
    }
#if NEMU_SCEMU_PREPARED
    else
    {
        ScemuModel module = model == NEMU_SYNTH_SC88PRO ? SCEMU_SC88PRO : SCEMU_SD90;
        switch (command)
        {
        case NEMU_SYNTH_OPEN:
            return nemu_scemu_open(module, *arg);
        case NEMU_SYNTH_CLOSE:
            nemu_scemu_close(module);
            return true;
        case NEMU_SYNTH_STATUS:
            *arg = nemu_scemu_pending(module);
            return true;
        case NEMU_SYNTH_MIDI:
        case NEMU_SYNTH_MIDI_B:
            return nemu_scemu_midi(module, command == NEMU_SYNTH_MIDI_B, data, *arg);
        case NEMU_SYNTH_RENDER:
            return nemu_scemu_render(module, data, *arg / NEMU_SYNTH_FRAME_BYTES);
        }
    }
#endif

    // The register bank exists even when the optional backend is absent.
    return command == NEMU_SYNTH_CLOSE;
}

static bool synth_command(unsigned model)
{
    Synth *synth = &synths[model];
    uint32_t command = synth->regs[NEMU_SYNTH_CMD / 4];
    uint32_t *arg = &synth->regs[NEMU_SYNTH_ARG / 4];

    if (command == NEMU_SYNTH_OPEN || command == NEMU_SYNTH_CLOSE)
    {
        bool ok = run_command(model, command, arg, NULL);
        synth->open = ok && command == NEMU_SYNTH_OPEN;
        return ok;
    }

    if (!synth->open)
        return false;

    if (command == NEMU_SYNTH_STATUS)
        return run_command(model, command, arg, NULL);

    const paddr_t addr = synth->regs[NEMU_SYNTH_DMA / 4];
    if (*arg == 0 || *arg > NEMU_SYNTH_BLOCK_BYTES || addr % NEMU_SYNTH_BLOCK_BYTES != 0 || !in_pmem_range(addr, (int)*arg))
        return false;

    _Static_assert(sizeof(int16_t[2]) == NEMU_SYNTH_FRAME_BYTES, "MIDI output requires signed 16-bit stereo");
    if (command == NEMU_SYNTH_RENDER && *arg % NEMU_SYNTH_FRAME_BYTES != 0)
        return false;

    if (!run_command(model, command, arg, guest_to_host(addr)))
        return false;

#if (NEMU_SC55_PREPARED || NEMU_SCEMU_PREPARED) && (defined(CONFIG_ISA_riscv32) || defined(CONFIG_ISA_riscv64))
    // DMA bypasses paddr_write(), including its translated-code invalidation.
    if (command == NEMU_SYNTH_RENDER && unlikely(isa_jit_invalidation_active))
        isa_jit_invalidate_paddr(addr, (int)*arg);
#endif
    return true;
}

static void synth_io(unsigned model, uint32_t offset, int len, bool is_write)
{
    uint32_t *regs = synths[model].regs;
    if (len != 4 || offset % 4 != 0 || (is_write && offset == NEMU_SYNTH_OK))
        regs[NEMU_SYNTH_OK / 4] = 0;
    else if (is_write && offset == NEMU_SYNTH_CMD)
        regs[NEMU_SYNTH_OK / 4] = synth_command(model);
}

// MMIO callbacks receive offsets relative to their own bank.
static void sc55_io(uint32_t offset, int len, bool is_write)
{
    synth_io(NEMU_SYNTH_SC55, offset, len, is_write);
}

static void sc88pro_io(uint32_t offset, int len, bool is_write)
{
    synth_io(NEMU_SYNTH_SC88PRO, offset, len, is_write);
}

static void sd90_io(uint32_t offset, int len, bool is_write)
{
    synth_io(NEMU_SYNTH_SD90, offset, len, is_write);
}

static void init_synth(unsigned model, const char *name, io_callback_t callback)
{
    Synth *synth = &synths[model];
    synth->regs = (uint32_t *)new_space(NEMU_SYNTH_MMIO_SIZE);
    memset(synth->regs, 0, NEMU_SYNTH_MMIO_SIZE);
    add_mmio_map(name, NEMU_SYNTH_ADDR(model), synth->regs, NEMU_SYNTH_MMIO_SIZE, callback);
}

void init_synths(void)
{
    init_synth(NEMU_SYNTH_SC55, "sc55", sc55_io);
    init_synth(NEMU_SYNTH_SC88PRO, "sc88pro", sc88pro_io);
    init_synth(NEMU_SYNTH_SD90, "sd90", sd90_io);
}
