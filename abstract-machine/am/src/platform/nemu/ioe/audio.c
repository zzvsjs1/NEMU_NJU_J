#include <am.h>
#include <nemu.h>

#define AUDIO_FREQ_ADDR (AUDIO_ADDR + 0x00)
#define AUDIO_CHANNELS_ADDR (AUDIO_ADDR + 0x04)
#define AUDIO_SAMPLES_ADDR (AUDIO_ADDR + 0x08)
#define AUDIO_SBUF_SIZE_ADDR (AUDIO_ADDR + 0x0c)
#define AUDIO_INIT_ADDR (AUDIO_ADDR + 0x10)
#define AUDIO_COUNT_ADDR (AUDIO_ADDR + 0x14)
#define AUDIO_BULK_SRC_ADDR (AUDIO_ADDR + 0x18)
#define AUDIO_BULK_LEN_ADDR (AUDIO_ADDR + 0x1c)
#define AUDIO_BULK_CMD_ADDR (AUDIO_ADDR + 0x20)
#define AUDIO_BULK_CMD_APPEND 1u

/* Only the capacity is immutable. NEMU owns the live occupancy count. */
static uint32_t buffer_size;

void __am_audio_init()
{
    // Do nothing, delay subsystem init in ctrl call.
}

void __am_audio_config(AM_AUDIO_CONFIG_T *cfg)
{
    cfg->present = true;

    // Get buffer size.
    cfg->bufsize = inl(AUDIO_SBUF_SIZE_ADDR);
    buffer_size = cfg->bufsize;
}

void __am_audio_status(AM_AUDIO_STATUS_T *stat)
{
    // Read count from register.
    stat->count = inl(AUDIO_COUNT_ADDR);
}

void __am_audio_ctrl(AM_AUDIO_CTRL_T *ctrl)
{
    /* The init register is the commit point: NEMU samples the three format
     * registers when this is written, then recreates the host audio stream.
     */
    outl(AUDIO_FREQ_ADDR, ctrl->freq);
    outl(AUDIO_CHANNELS_ADDR, ctrl->channels);
    outl(AUDIO_SAMPLES_ADDR, ctrl->samples);

    // Start init in here, we need to make sure all the necessary data is ready.
    outl(AUDIO_INIT_ADDR, 1);
}

void __am_audio_try_play(AM_AUDIO_TRY_PLAY_T *ctl)
{
    ctl->written = 0;
    const uintptr_t start = (uintptr_t)ctl->buf.start;
    const uintptr_t end = (uintptr_t)ctl->buf.end;

    if (end <= start)
        return;

    if (!buffer_size)
        buffer_size = inl(AUDIO_SBUF_SIZE_ADDR);

    const uint32_t used = inl(AUDIO_COUNT_ADDR);
    if (used >= buffer_size)
        return;

    /* The single guest producer cannot race another append. The host
     * callback can only increase the space available before this commit. */
    const uint32_t available = buffer_size - used;
    const uint32_t len = end - start < available ? end - start : available;
    outl(AUDIO_BULK_SRC_ADDR, start);
    outl(AUDIO_BULK_LEN_ADDR, len);
    outl(AUDIO_BULK_CMD_ADDR, AUDIO_BULK_CMD_APPEND);
    ctl->written = len;
}

void __am_audio_play(AM_AUDIO_PLAY_T *ctl)
{
    /* Legacy bare-metal callers have no short-write result and expect all
     * bytes to play. Nanos uses AUDIO_TRY_PLAY exclusively on NEMU. */
    AM_AUDIO_TRY_PLAY_T request = {.buf = ctl->buf};

    while ((uintptr_t)request.buf.start < (uintptr_t)request.buf.end)
    {
        __am_audio_try_play(&request);
        request.buf.start = (uint8_t *)request.buf.start + request.written;
    }
}
