#include <am.h>
#include <klib.h>
#include <nemu.h>

/* AM links kernel storage at its NEMU physical address. User pages can be
 * discontiguous. Each transfer finishes before returning to the guest, so
 * all three register banks can share one aligned DMA buffer. */
static uint8_t dma_buffer[NEMU_SYNTH_BLOCK_BYTES] __attribute__((aligned(NEMU_SYNTH_BLOCK_BYTES)));

static volatile uint32_t *synth_regs(uint32_t model)
{
    return model < NEMU_SYNTH_COUNT ? (volatile uint32_t *)(uintptr_t)NEMU_SYNTH_ADDR(model) : NULL;
}

static bool synth_command(volatile uint32_t *regs, uint32_t command, uint32_t argument)
{
    regs[NEMU_SYNTH_ARG / 4] = argument;
    /* MMIO is synchronous. Keep ordinary DMA-buffer accesses on their side
     * of the command even when the compiler inlines the surrounding copies. */
    asm volatile("" ::: "memory");
    regs[NEMU_SYNTH_CMD / 4] = command;
    bool ok = regs[NEMU_SYNTH_OK / 4] != 0;
    asm volatile("" ::: "memory");
    return ok;
}

void __am_synth_ctrl(AM_SYNTH_CTRL_T *ctrl)
{
    volatile uint32_t *regs = synth_regs(ctrl->model);
    ctrl->ok = regs && synth_command(regs, ctrl->sample_rate ? NEMU_SYNTH_OPEN : NEMU_SYNTH_CLOSE, ctrl->sample_rate);
}

void __am_synth_status(AM_SYNTH_STATUS_T *status)
{
    volatile uint32_t *regs = synth_regs(status->model);
    status->ok = regs && synth_command(regs, NEMU_SYNTH_STATUS, 0);
    status->pending = status->ok ? regs[NEMU_SYNTH_ARG / 4] : 0;
}

static size_t synth_transfer(uint32_t model, uint32_t command, const uint8_t *midi, uint8_t *pcm, size_t length)
{
    volatile uint32_t *regs = synth_regs(model);
    if (!regs || length == 0 || (midi == NULL && pcm == NULL))
        return 0;

    regs[NEMU_SYNTH_DMA / 4] = (uint32_t)(uintptr_t)dma_buffer;

    for (size_t offset = 0; offset < length;)
    {
        size_t bytes = length - offset;
        if (bytes > sizeof(dma_buffer))
            bytes = sizeof(dma_buffer);

        if (midi != NULL)
            memcpy(dma_buffer, midi + offset, bytes);

        if (!synth_command(regs, command, bytes))
            return offset;

        if (pcm != NULL)
            memcpy(pcm + offset, dma_buffer, bytes);

        offset += bytes;
    }

    return length;
}

void __am_synth_midi(AM_SYNTH_MIDI_T *midi)
{
    uint32_t command = midi->port_b ? NEMU_SYNTH_MIDI_B : NEMU_SYNTH_MIDI;
    midi->bytes = synth_transfer(midi->model, command, midi->data, NULL, midi->bytes);
}

void __am_synth_render(AM_SYNTH_RENDER_T *render)
{
    render->bytes = render->bytes % NEMU_SYNTH_FRAME_BYTES == 0 ? synth_transfer(render->model, NEMU_SYNTH_RENDER, NULL, render->data, render->bytes) : 0;
}
