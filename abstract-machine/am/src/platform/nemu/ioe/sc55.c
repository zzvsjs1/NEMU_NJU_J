#include <am.h>
#include <klib.h>
#include <nemu.h>

/* SC55_ADDR is MMIO on every NEMU guest, including x86. */
#define SC55_REG(offset) (*(volatile uint32_t *)(uintptr_t)(SC55_ADDR + (offset)))

/* AM links kernel storage at its NEMU physical address. NEMU also passes
 * MIPS32 kseg0 addresses through unchanged. User pages can be discontiguous. */
static uint8_t dma_buffer[NEMU_SC55_BLOCK_BYTES] __attribute__((aligned(NEMU_SC55_BLOCK_BYTES)));

static bool sc55_command(uint32_t command, uint32_t argument)
{
    SC55_REG(NEMU_SC55_ARG) = argument;
    /* MMIO is synchronous. Keep ordinary DMA-buffer accesses on their side
     * of the command even when the compiler inlines the surrounding copies. */
    asm volatile("" ::: "memory");
    SC55_REG(NEMU_SC55_CMD) = command;
    bool ok = SC55_REG(NEMU_SC55_OK) != 0;
    asm volatile("" ::: "memory");
    return ok;
}

void __am_sc55_ctrl(AM_SC55_CTRL_T *ctrl)
{
    ctrl->ok = sc55_command(ctrl->sample_rate ? NEMU_SC55_OPEN : NEMU_SC55_CLOSE, ctrl->sample_rate);
}

void __am_sc55_status(AM_SC55_STATUS_T *status)
{
    status->ok = sc55_command(NEMU_SC55_STATUS, 0);
    status->pending = status->ok ? SC55_REG(NEMU_SC55_ARG) : 0;
}

static size_t sc55_transfer(const uint8_t *midi, uint8_t *pcm, size_t length)
{
    if (length == 0 || (midi == NULL && pcm == NULL))
        return 0;

    SC55_REG(NEMU_SC55_DMA) = (uint32_t)(uintptr_t)dma_buffer;

    for (size_t offset = 0; offset < length;)
    {
        size_t bytes = length - offset;
        if (bytes > sizeof(dma_buffer))
            bytes = sizeof(dma_buffer);

        if (midi != NULL)
            memcpy(dma_buffer, midi + offset, bytes);

        if (!sc55_command(midi != NULL ? NEMU_SC55_MIDI : NEMU_SC55_RENDER, bytes))
            return offset;

        if (pcm != NULL)
            memcpy(pcm + offset, dma_buffer, bytes);

        offset += bytes;
    }

    return length;
}

void __am_sc55_midi(AM_SC55_MIDI_T *midi)
{
    midi->bytes = sc55_transfer(midi->data, NULL, midi->bytes);
}

void __am_sc55_render(AM_SC55_RENDER_T *render)
{
    render->bytes = render->bytes % NEMU_SC55_FRAME_BYTES == 0 ? sc55_transfer(NULL, render->data, render->bytes) : 0;
}
