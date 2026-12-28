#include "am.h"
#include "debug.h"
#include <common.h>
#include <memory.h>
#include <proc.h>
#include <stdint.h>
#include <sys/audio.h>
#include <sys/framebuffer.h>
#include <sys/synth.h>
#include "fs_internal.h"
#include "pagewalk.h"

void syscall_request_resched(void);

#if defined(__PLATFORM_NEMU)
#define NEMU_PLATFORM_CONSTANTS_ONLY
#include <nemu.h>
#undef NEMU_PLATFORM_CONSTANTS_ONLY
#endif

#if defined(__ARCH_X86_NEMU) || defined(__ARCH_MIPS32_NEMU) || defined(__ARCH_RISCV32_NEMU) || defined(__ARCH_RISCV64_NEMU)
#define NEMU_LAZY_FB_CAPTURE 1
#define VGACTL_REG_ADDR(reg) (VGACTL_ADDR + (reg) * sizeof(uint32_t))

static inline void fb_mmio_outl(uintptr_t addr, uint32_t data)
{
#if defined(__ARCH_X86_NEMU)
    /*
     * x86-nemu exposes the VGA control block on the port-I/O bus.  The other
     * NEMU targets use memory-mapped device registers at the same logical
     * offsets, so keep one capture path and swap only the bus operation here.
     */
    asm volatile("outl %%eax, %%dx" : : "a"(data), "d"((uint16_t)addr));
#else
    *(volatile uint32_t *)addr = data;
#endif
}
#else
#define NEMU_LAZY_FB_CAPTURE 0
#endif

#if defined(MULTIPROGRAM) && !defined(TIME_SHARING)
#define MULTIPROGRAM_YIELD() yield()
#else
#define MULTIPROGRAM_YIELD()
#endif

#define NAME(key) [AM_KEY_##key] = #key,

static const char *keyname[256] __attribute__((used)) = {[AM_KEY_NONE] = "NONE", AM_KEYS(NAME)};

/*
 * All foreground apps share one physical /dev/framebuffer. If a smaller app such as
 * Bird is centred on the screen, then a wider app such as NSlider can paint
 * outside Bird's canvas. When we later switch back to Bird, Bird may repaint
 * only its own canvas, leaving stale pixels around it.
 *
 * Keep one full-screen backing store for each switchable foreground PCB, but
 * do not eagerly mirror the visible app's frames on NEMU. A foreground frame
 * already reaches the physical display through AM_GPU_FBDRAW; copying the same
 * pixels into a Nanos buffer costs another large guest-side memcpy under
 * emulation, which is too expensive for frame-heavy programs. The physical
 * display is therefore treated as the hot backing while an app is foreground.
 * When that app is switched away, NEMU snapshots the physical display into its
 * private backing store once. Background writers still update only their own
 * private backing store because they must not disturb the visible app.
 */
static int fb_screen_w = 0;
static int fb_screen_h = 0;
static uint32_t *fb_backing[NR_FOREGROUND_PROC] = {};
static bool fb_backing_stale[NR_FOREGROUND_PROC] = {};
static bool fb_backing_ready = false;

#if NEMU_LAZY_FB_CAPTURE
static uint32_t fb_cursor[NR_FOREGROUND_PROC];

static void fb_set_cursor(uint32_t shape)
{
    /* The host tracks motion. Only changes to the pointer shape cross MMIO. */
    fb_mmio_outl(VGACTL_REG_ADDR(NEMU_VGACTL_BLIT_SRC), shape);
    fb_mmio_outl(VGACTL_REG_ADDR(NEMU_VGACTL_BLIT_CMD), NEMU_VGACTL_BLIT_CMD_CURSOR);
}
#endif

#if defined(__ISA_MIPS32__) && defined(NANOS_INIT_MIPS32_PA4)
/*
 * NEMU's accelerated framebuffer device consumes its source synchronously, but
 * the MMIO callback cannot raise and retry a guest TLB refill halfway through
 * that host-side copy.  A scheduled process therefore copies foreground pixels
 * into this direct-mapped kernel bounce buffer first.  Guest CPU loads perform
 * any required refills normally; the subsequent device transfer sees only a
 * stable kseg address.  One page covers a complete row at NEMU's maximum
 * supported width and avoids allocating this storage on any other ISA.
 */
static uint32_t fb_user_bounce[PGSIZE / sizeof(uint32_t)] __attribute__((aligned(PGSIZE)));
#endif

/*
 * Audio is also a foreground-owned physical device. PAL and Bird keep their
 * own userspace SDL state after a hotkey switch, but NEMU has only one host
 * SDL audio device. If Bird opens 44100 Hz audio and we later switch back to
 * PAL, PAL will not call SDL_OpenAudio() again because its process still thinks
 * the device is open. Without restoring PAL's saved hardware format, NEMU keeps
 * playing one app's samples through another app's host configuration, which
 * makes the music sound sped up, slowed down, or distorted.
 */
/* A zero frequency marks a slot that has never configured audio. The physical
 * device can also be started by a child outside these foreground slots. */
static AudioConfig audio_state[NR_FOREGROUND_PROC] = {};
static bool audio_started = false;
static bool audio_restore_pending = false;

static size_t round_up_to_page(size_t size)
{
    return (size + PGSIZE - 1) & ~(size_t)(PGSIZE - 1);
}

size_t framebuffer_size(void)
{
    return (size_t)fb_screen_w * (size_t)fb_screen_h * sizeof(uint32_t);
}

static void init_fb_backing(void)
{
    const AM_GPU_CONFIG_T cfg = io_read(AM_GPU_CONFIG);
    assert(cfg.present && cfg.width > 0 && cfg.height > 0);

    fb_screen_w = cfg.width;
    fb_screen_h = cfg.height;

    const size_t fb_size = framebuffer_size();
    const size_t alloc_size = round_up_to_page(fb_size);
    const size_t nr_page = alloc_size / PGSIZE;

    for (int i = 0; i < NR_FOREGROUND_PROC; i++)
    {
        fb_backing[i] = new_page(nr_page);
        memset(fb_backing[i], 0, alloc_size);
        fb_backing_stale[i] = false;
    }

    fb_backing_ready = true;
}

static bool valid_foreground_index(int owner)
{
    return owner >= 0 && owner < NR_FOREGROUND_PROC;
}

static bool owns_display(int owner)
{
#if defined(__ISA_MIPS32__)
    if (owner < 0)
    {
        return true;
    }
#endif

    return owner == foreground_pcb_index();
}

static void update_fb_backing(int owner, const void *buf, size_t offset, size_t len)
{
    /*
     * Copy the exact byte range that userspace wrote, rather than reconstructing
     * rows from width/height. Multi-row writes and one-row writes then share the
     * same private-backing semantics, independent of how the app grouped pixels.
     */
    if (!fb_backing_ready || !valid_foreground_index(owner) || buf == NULL || len == 0)
    {
        return;
    }

    memcpy((uint8_t *)fb_backing[owner] + offset, buf, len);
    fb_backing_stale[owner] = false;
}

static void fb_capture_slot_if_stale(int owner)
{
    if (!fb_backing_ready)
    {
        return;
    }

    if (!valid_foreground_index(owner) || !fb_backing_stale[owner])
    {
        return;
    }

#if NEMU_LAZY_FB_CAPTURE
    /*
     * The visible NEMU framebuffer is the authoritative copy for the foreground
     * app while it is running. Capturing here materialises that hot physical
     * state into the app's private backing store exactly once per switch-away,
     * instead of paying for a full guest memcpy on every foreground frame.
     *
     * These registers are intentionally platform-private: they are used only by
     * the kernel/device layer to preserve foreground ownership semantics, not as
     * a public Navy or application ABI.
     */
    fb_mmio_outl(VGACTL_REG_ADDR(NEMU_VGACTL_CAPTURE_DST), (uintptr_t)fb_backing[owner]);
    fb_mmio_outl(VGACTL_REG_ADDR(NEMU_VGACTL_CAPTURE_CMD), NEMU_VGACTL_CAPTURE_CMD_COPY);
    fb_backing_stale[owner] = false;
#else
    /*
     * Non-NEMU platforms do not have the hidden capture command. They keep eager
     * backing semantics on foreground writes, so a stale backing should not be
     * created there; clearing it here prevents an impossible capture from leaving
     * the process permanently unrestorable if a future platform path marks it.
     */
    fb_backing_stale[owner] = false;
#endif
}

void device_capture_foreground_before_switch(void)
{
    fb_capture_slot_if_stale(foreground_pcb_index());
}

// Restore the selected foreground app's private backing store to the display.
static void fb_restore_foreground(void)
{
    if (!fb_backing_ready)
    {
        return;
    }

    const int owner = foreground_pcb_index();

    if (!valid_foreground_index(owner))
    {
        return;
    }

    io_write(AM_GPU_FBDRAW, 0, 0, fb_backing[owner], fb_screen_w, fb_screen_h, true);

#if NEMU_LAZY_FB_CAPTURE
    fb_set_cursor(fb_cursor[owner]);
#endif
}

static void audio_program(const AudioConfig *config)
{
    io_write(AM_AUDIO_CTRL, .freq = config->freq, .channels = config->channels, .samples = config->samples);
    audio_started = true;
}

static void audio_remember_current(const AudioConfig *config)
{
    /*
     * Userspace SDL state survives a foreground switch, but the single physical
     * NEMU audio backend does not.  Remember only the hardware format here; queued
     * sample bytes are intentionally discarded when a foreground owner is restored.
     */
    const int owner = current_pcb_index();

    if (owner < 0 || owner >= NR_FOREGROUND_PROC)
    {
        return;
    }

    audio_state[owner] = *config;
}

static void audio_restore_foreground(void)
{
    const int owner = foreground_pcb_index();

    if (owner < 0 || owner >= NR_FOREGROUND_PROC)
    {
        return;
    }

    const AudioConfig *state = &audio_state[owner];

    if (state->freq == 0)
    {
        return;
    }

    /*
     * Reprogramming AM_AUDIO_CTRL resets both the AM stream-buffer write pointer
     * and NEMU's host SDL audio stream. Do it when the selected app is about to
     * run, not inside the old app's key-event syscall, because miniSDL calls its
     * audio callback once after polling events. Restoring here prevents the old
     * app from writing one last callback through the new app's audio format.
     */
    audio_program(state);
}

void device_note_foreground_switch(void)
{
    audio_restore_pending = true;
}

void device_restore_foreground_on_schedule(void)
{
    if (!audio_restore_pending)
    {
        return;
    }

    audio_restore_pending = false;
    fb_restore_foreground();
    audio_restore_foreground();
}

static bool handle_foreground_hotkey(AM_INPUT_KEYBRD_T *keyboard)
{
    // AM numbers the function keys consecutively. Consume both edges of each hotkey.
    const int index = keyboard->keycode - AM_KEY_F1;
    if (index < 0 || index >= NR_FOREGROUND_PROC)
    {
        return false;
    }

    if (keyboard->keydown && switch_fg_pcb(index))
    {
        syscall_request_resched();
    }

    return true;
}

static const char *mouse_button_name(int button)
{
    switch (button)
    {
    case AM_MOUSE_BUTTON_LEFT:
        return "LEFT";
    case AM_MOUSE_BUTTON_MIDDLE:
        return "MIDDLE";
    case AM_MOUSE_BUTTON_RIGHT:
        return "RIGHT";
    case AM_MOUSE_BUTTON_WHEELUP:
        return "WHEELUP";
    case AM_MOUSE_BUTTON_WHEELDOWN:
        return "WHEELDOWN";
    default:
        return "NONE";
    }
}

static size_t format_mouse_event(char *event, size_t event_size, AM_INPUT_MOUSE_T mouse)
{
    int format_len = 0;

    switch (mouse.type)
    {
    case AM_MOUSE_MOVE:
        format_len = snprintf(event, event_size, "mm %d %d %d\n", mouse.x, mouse.y, mouse.buttons);
        break;
    case AM_MOUSE_BUTTON_DOWN:
        format_len = snprintf(event, event_size, "md %s %d %d %d\n", mouse_button_name(mouse.button), mouse.x, mouse.y, mouse.buttons);
        break;
    case AM_MOUSE_BUTTON_UP:
        format_len = snprintf(event, event_size, "mu %s %d %d %d\n", mouse_button_name(mouse.button), mouse.x, mouse.y, mouse.buttons);
        break;
    case AM_MOUSE_WHEEL:
        format_len = snprintf(event, event_size, "mw %d %d %d %d %d\n", mouse.wheel_x, mouse.wheel_y, mouse.x, mouse.y, mouse.buttons);
        break;
    default:
        return 0;
    }

    if (format_len < 0 || (size_t)format_len >= event_size)
    {
        Log("format_mouse_event failed, len=%d", format_len);
        return 0;
    }

    return (size_t)format_len;
}

static size_t copy_event_record(void *buf, size_t len, const char *event, size_t event_len)
{
    /* Each input read consumes one record, even when the buffer only fits a prefix. */
    const size_t write_len = event_len > len ? len : event_len;
    memcpy(buf, event, write_len);
    return write_len;
}

size_t keyboard_read(void *buf, size_t offset, size_t len)
{
    (void)offset;
    if (len == 0)
        return 0;

    AM_INPUT_KEYBRD_T keyboard = io_read(AM_INPUT_KEYBRD);

    if (keyboard.keycode == AM_KEY_NONE)
    {
        return 0;
    }

    if (handle_foreground_hotkey(&keyboard))
    {
        return 0;
    }

    const char *prefix = keyboard.keydown ? "kd" : "ku";
    const char *name = keyname[keyboard.keycode];
    char event[32];
    const int format_len = snprintf(event, sizeof(event), "%s %s\n", prefix, name);

    if (format_len < 0 || format_len >= (int)sizeof(event))
    {
        Log("read_keyboard_event format failed, len=%d", format_len);
        return 0;
    }

    return copy_event_record(buf, len, event, (size_t)format_len);
}

size_t mouse_read(void *buf, size_t offset, size_t len)
{
    (void)offset;
    if (len == 0)
        return 0;

    AM_INPUT_MOUSE_T mouse = io_read(AM_INPUT_MOUSE);

    if (mouse.type == AM_MOUSE_NONE)
    {
        return 0;
    }

    char event[64];
    const size_t event_len = format_mouse_event(event, sizeof(event), mouse);

    if (event_len == 0)
    {
        return 0;
    }

    return copy_event_record(buf, len, event, event_len);
}

size_t serial_write(const void *buf, size_t offset, size_t len)
{
    (void)offset;
    const char *buff = (const char *)buf;

    for (size_t i = 0; i < len; i++)
    {
        putch(buff[i]);
    }

    return len;
}

int framebuffer_ioctl(unsigned long request, void *argument)
{
    if (request != FRAMEBUFFER_GET_INFO && request != FRAMEBUFFER_SET_CURSOR)
    {
        return -FS_ENOTTY;
    }

    if (argument == NULL)
    {
        return -FS_EFAULT;
    }

    if (request == FRAMEBUFFER_SET_CURSOR)
    {
#if NEMU_LAZY_FB_CAPTURE
        uint32_t shape;
        memcpy(&shape, argument, sizeof(shape));

        if (shape >= FRAMEBUFFER_CURSOR_COUNT)
        {
            return -FS_EINVAL;
        }

        const int owner = current_pcb_index();

        if (valid_foreground_index(owner))
        {
            fb_cursor[owner] = shape;
        }

        if (owns_display(owner))
        {
            fb_set_cursor(shape);
        }

        return 0;
#else
        return -FS_ENOTTY;
#endif
    }

    const FramebufferInfo info = {.width = fb_screen_w, .height = fb_screen_h};
    memcpy(argument, &info, sizeof(info));
    return 0;
}

/* A linear write can start or end partway through a row. Draw the partial
 * rows separately and batch complete rows into one rectangle when possible. */
static void draw_framebuffer(const void *buf, size_t offset, size_t len)
{
    const uint8_t *source = buf;
    const size_t width = (size_t)fb_screen_w;
    size_t position = offset / sizeof(uint32_t);
    size_t remaining = len / sizeof(uint32_t);

    while (remaining > 0)
    {
        size_t batch = remaining;
#if defined(__ISA_MIPS32__) && defined(NANOS_INIT_MIPS32_PA4)
        const size_t capacity = sizeof(fb_user_bounce) / sizeof(fb_user_bounce[0]);
        if (batch > capacity)
            batch = capacity;
#endif

        const size_t column = position % width;
        const size_t draw_width = batch < width - column ? batch : width - column;
        const size_t draw_height = draw_width == width ? batch / width : 1;
        const size_t count = draw_width * draw_height;
        void *pixels = (void *)source;

#if defined(__ISA_MIPS32__) && defined(NANOS_INIT_MIPS32_PA4)
        memcpy(fb_user_bounce, source, count * sizeof(uint32_t));
        pixels = fb_user_bounce;
#endif
        io_write(AM_GPU_FBDRAW, (int)column, (int)(position / width), pixels,
                 (int)draw_width, (int)draw_height, count == remaining);

        source += count * sizeof(uint32_t);
        position += count;
        remaining -= count;
    }
}

size_t framebuffer_write(const void *buf, size_t offset, size_t len)
{
    assert(fb_backing_ready);
    if (len == 0)
        return 0;

    const size_t size = framebuffer_size();
    if (offset % sizeof(uint32_t) != 0 || len % sizeof(uint32_t) != 0 ||
        offset > size || len > size - offset)
        return (size_t)-FS_EINVAL;

    const int owner = current_pcb_index();

    if (!owns_display(owner))
    {
        update_fb_backing(owner, buf, offset, len);
        return len;
    }

    draw_framebuffer(buf, offset, len);

#if NEMU_LAZY_FB_CAPTURE
    /*
     * Do not copy foreground frames into the private backing store on NEMU. The
     * AM_GPU_FBDRAW path has already presented the frame to the physical display,
     * which remains the hot backing until this app is switched away and captured.
     */
    if (valid_foreground_index(owner))
    {
        fb_backing_stale[owner] = true;
    }
#else
    /*
     * Conservative fallback: without the NEMU capture register, keep the old
     * eager backing behaviour so a later restore still has current pixels.
     */
    update_fb_backing(owner, buf, offset, len);
#endif

    return len;
}

int audio_ioctl(unsigned long request, void *argument)
{
    if (request != AUDIO_SET_CONFIG)
        return -FS_ENOTTY;

    if (argument == NULL)
        return -FS_EFAULT;

    /* Take one aligned copy before validating or changing the live stream. */
    AudioConfig config;
    memcpy(&config, argument, sizeof(config));
    if (!audio_config_valid(&config))
        return -FS_EINVAL;

    audio_remember_current(&config);
    audio_program(&config);
    return 0;
}

static int32_t audio_free_bytes(void)
{
    int capacity = io_read(AM_AUDIO_CONFIG).bufsize;
    int used = io_read(AM_AUDIO_STATUS).count;
    return used >= capacity ? 0 : capacity - used;
}

size_t audio_read(void *buf, size_t offset, size_t len)
{
    (void)offset;
    if (len == 0)
        return 0;

    int32_t available = audio_free_bytes();
    size_t count = len < sizeof(available) ? len : sizeof(available);
    memcpy(buf, &available, count);
    return count;
}

size_t audio_write(const void *buf, size_t offset, size_t len)
{
    (void)offset;
    if (len == 0)
        return 0;

    /* No callback drains the hardware queue until the first configuration. */
    if (!audio_started)
        return (size_t)-FS_EINVAL;

    size_t written = 0;
    while (written < len)
    {
        size_t chunk = audio_free_bytes();
        if (chunk == 0)
        {
            MULTIPROGRAM_YIELD();
            continue;
        }

        if (chunk > len - written)
            chunk = len - written;

        uint8_t *start = (uint8_t *)buf + written;
#if defined(__ISA_MIPS32__) && defined(NANOS_INIT_MIPS32_PA4)
        /* A bulk MMIO read cannot trigger a MIPS software TLB refill. Submit
         * the direct-mapped backing page, stopping at each user page boundary
         * because successive virtual pages may be physically discontiguous. */
        if (current != NULL && current->as.ptr != NULL)
        {
            uintptr_t address = (uintptr_t)start;
            uint8_t *page = nanos_pagewalk_lookup_page(current->as.ptr, address);
            if (page == NULL)
                return written ? written : (size_t)-FS_EFAULT;

            size_t in_page = address & (PGSIZE - 1);
            if (chunk > PGSIZE - in_page)
                chunk = PGSIZE - in_page;

            start = page + in_page;
        }
#endif
        Area samples = {.start = start, .end = start + chunk};
        io_write(AM_AUDIO_PLAY, samples);
        written += chunk;
    }

    return written;
}

#if defined(__PLATFORM_NEMU)
/* The filesystem binds each node to a fixed model ID, which is passed
 * unchanged through AM to the NEMU controller. */
_Static_assert((uint32_t)SYNTH_MODEL_SC55 == NEMU_SYNTH_SC55 &&
               (uint32_t)SYNTH_MODEL_SC88PRO == NEMU_SYNTH_SC88PRO &&
               (uint32_t)SYNTH_MODEL_SD90 == NEMU_SYNTH_SD90 &&
               (uint32_t)SYNTH_MODEL_COUNT == NEMU_SYNTH_COUNT, "Synth model IDs must match NEMU");

typedef struct
{
    enum { SYNTH_FREE, SYNTH_AWAITING_RATE, SYNTH_READY } state;
    bool port_b;
} SynthSession;

/* Each model has one exclusive open description. Duplicated and inherited
 * descriptors share its port and release the hardware on the last close. */
static SynthSession synth_sessions[SYNTH_MODEL_COUNT];

int synth_acquire(uint32_t model, int flags)
{
    if ((flags & FS_O_ACCMODE) != FS_O_RDWR)
        return -FS_EINVAL;

    SynthSession *session = &synth_sessions[model];
    if (session->state != SYNTH_FREE)
        return -FS_EBUSY;

    *session = (SynthSession){.state = SYNTH_AWAITING_RATE};
    return 0;
}

void synth_release(uint32_t model)
{
    SynthSession *session = &synth_sessions[model];
    if (session->state == SYNTH_READY)
    {
        AM_SYNTH_CTRL_T ctrl = {.sample_rate = 0, .model = model};
        ioe_write(AM_SYNTH_CTRL, &ctrl);
        if (!ctrl.ok)
            Log("%s close failed", synth_model_path(model));
    }

    session->state = SYNTH_FREE;
}

int synth_ioctl(uint32_t model, unsigned long request, void *argument)
{
    SynthSession *session = &synth_sessions[model];
    if (request != SYNTH_SET_SAMPLE_RATE && request != SYNTH_SET_PORT && request != SYNTH_GET_PENDING)
    {
        return -FS_ENOTTY;
    }

    if (argument == NULL)
    {
        return -FS_EFAULT;
    }

    if ((request == SYNTH_SET_PORT || request == SYNTH_GET_PENDING) && session->state != SYNTH_READY)
    {
        return -FS_EINVAL;
    }

    if (request == SYNTH_SET_PORT)
    {
        uint32_t port;
        memcpy(&port, argument, sizeof(port));

        if (port > 1 || (port == 1 && model == SYNTH_MODEL_SC55))
        {
            return -FS_EINVAL;
        }

        session->port_b = port == 1;
        return 0;
    }

    if (request == SYNTH_GET_PENDING)
    {
        AM_SYNTH_STATUS_T status = {.model = model};
        ioe_write(AM_SYNTH_STATUS, &status);

        if (!status.ok)
        {
            return -FS_ENOTTY;
        }

        memcpy(argument, &status.pending, sizeof(status.pending));
        return 0;
    }

    /* Opening the hardware resets the synthesiser. A duplicate descriptor
     * must not reset an active session underneath another user of it. */
    if (session->state != SYNTH_AWAITING_RATE)
    {
        return -FS_EBUSY;
    }

    uint32_t rate;
    memcpy(&rate, argument, sizeof(rate));

    if (rate < NEMU_SYNTH_MIN_RATE || rate > INT32_MAX ||
        (model != SYNTH_MODEL_SC55 && rate != synth_model_rate(model)))
    {
        return -FS_EINVAL;
    }

    AM_SYNTH_CTRL_T ctrl = {.sample_rate = rate, .model = model};
    ioe_write(AM_SYNTH_CTRL, &ctrl);

    if (!ctrl.ok)
    {
        return -FS_EIO;
    }

    session->state = SYNTH_READY;
    return 0;
}

size_t synth_write(uint32_t model, const void *buf, size_t len)
{
    const SynthSession *session = &synth_sessions[model];
    if (len == 0)
        return 0;

    if (session->state != SYNTH_READY)
        return (size_t)-FS_EINVAL;

    AM_SYNTH_MIDI_T midi = {.data = buf, .bytes = len, .port_b = session->port_b, .model = model};
    ioe_write(AM_SYNTH_MIDI, &midi);
    return midi.bytes ? midi.bytes : (size_t)-FS_EIO;
}

size_t synth_read(uint32_t model, void *buf, size_t len)
{
    if (len == 0)
        return 0;

    if (synth_sessions[model].state != SYNTH_READY || len % NEMU_SYNTH_FRAME_BYTES != 0)
        return (size_t)-FS_EINVAL;

    AM_SYNTH_RENDER_T render = {.data = buf, .bytes = len, .model = model};
    ioe_write(AM_SYNTH_RENDER, &render);
    return render.bytes ? render.bytes : (size_t)-FS_EIO;
}
#endif

void init_device()
{
    Log("Initializing devices...");
    ioe_init();
    init_fb_backing();
}
