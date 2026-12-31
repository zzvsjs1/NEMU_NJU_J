#include "am.h"
#include "debug.h"
#include <common.h>
#include <device.h>
#include <memory.h>
#include <poll.h>
#include <proc.h>
#include <stdint.h>
#include <sys/audio.h>
#include <sys/framebuffer.h>
#include <sys/synth.h>
#include "fs_internal.h"
#include "pagewalk.h"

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
    /* A command can synchronously read or update guest RAM. Keep ordinary
     * buffer accesses on the correct side of the volatile register write. */
    asm volatile("" ::: "memory");
    *(volatile uint32_t *)addr = data;
    asm volatile("" ::: "memory");
#endif
}
#else
#define NEMU_LAZY_FB_CAPTURE 0
#endif

#define NAME(key) [AM_KEY_##key] = #key,

static const char *const keyname[] = {[AM_KEY_NONE] = "NONE", AM_KEYS(NAME)};

/*
 * All foreground apps share one physical /dev/framebuffer. If a smaller app such as
 * Bird is centred on the screen, then a wider app such as NSlider can paint
 * outside Bird's canvas. When we later switch back to Bird, Bird may repaint
 * only its own canvas, leaving stale pixels around it.
 *
 * Keep one full-screen backing store for each switchable application group, but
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

static enum { FB_BACKING_VALID, FB_ON_SCREEN, FB_DISCARDED } fb_state[NR_FOREGROUND_PROC];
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

/* NWM clients have separate audio groups but no physical display slot.
 * Count open descriptions, leaving dup/fork reference counting to the FS. */
typedef struct
{
    AudioConfig config;
    unsigned opens;
    uint64_t updated_us;
    uint64_t queued_millionths; /* Fixed-point bytes for a virtual S16 stream. */
} AudioEndpoint;

static AudioEndpoint audio_state[MAX_NR_PROC];
static int previous_display;
static int previous_group;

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
        assert(fb_backing[i]);
        memset(fb_backing[i], 0, alloc_size);
        fb_state[i] = FB_BACKING_VALID;
    }

    fb_backing_ready = true;
}

static bool valid_foreground_index(int owner)
{
    return owner >= 0 && owner < NR_FOREGROUND_PROC;
}

static bool owns_display(int owner)
{
    return valid_foreground_index(owner) && owner == foreground_pcb_index();
}

static void prepare_fb_backing(int owner)
{
    /* Games have fixed display slots. A retired screen normally stays
     * private forever, so avoid clearing an entire frame on the exit path.
     * A later reuse must start blank unless every pixel is overwritten. */
    if (fb_state[owner] == FB_DISCARDED)
        memset(fb_backing[owner], 0, framebuffer_size());

    fb_state[owner] = FB_BACKING_VALID;
}

static size_t update_fb_backing(int owner, const uint8_t *source, size_t offset, size_t len)
{
    /* A full frame replaces every pixel. Partial writes need clean pixels
     * outside the replacement range when reusing a discarded screen. */
    if (offset || len != framebuffer_size())
        prepare_fb_backing(owner);

    const size_t bytes = len;
    uint8_t *destination = (uint8_t *)fb_backing[owner] + offset;

#if defined(__ARCH_RISCV32_NEMU) || defined(__ARCH_RISCV64_NEMU)
    const uintptr_t command = VGACTL_REG_ADDR(NEMU_VGACTL_BLIT_CMD);

    /* Both ends stay within one page per command. NEMU validates both
     * mappings before committing the copy and never dirties the screen. */
    while (len)
    {
        size_t count = PGSIZE - ((uintptr_t)source & (PGSIZE - 1));
        const size_t space = PGSIZE - ((uintptr_t)destination & (PGSIZE - 1));
        if (count > space)
            count = space;

        if (count > len)
            count = len;

#if UINTPTR_MAX > UINT32_MAX
        if ((uintptr_t)source > UINT32_MAX || (uintptr_t)destination > UINT32_MAX)
            break;
#endif

        fb_mmio_outl(VGACTL_REG_ADDR(NEMU_VGACTL_BLIT_SRC), (uintptr_t)source);
        fb_mmio_outl(VGACTL_REG_ADDR(NEMU_VGACTL_BLIT_POS), (uintptr_t)destination);
        fb_mmio_outl(VGACTL_REG_ADDR(NEMU_VGACTL_BLIT_SIZE), count);
        fb_mmio_outl(command, NEMU_VGACTL_BLIT_CMD_BACKING);

        if (*(volatile uint32_t *)command != NEMU_VGACTL_BLIT_BACKING_DONE)
            break;

        source += count;
        destination += count;
        len -= count;
    }
#endif

    /* Old NEMU versions leave unknown commands unacknowledged. The same
     * fallback serves other platforms and the remainder of a short copy. */
    if (len)
        memcpy(destination, source, len);

    fb_state[owner] = FB_BACKING_VALID;
    return bytes;
}

void device_capture_foreground_before_switch(void)
{
    previous_display = foreground_pcb_index();
    previous_group = foreground_group_id();

#if !defined(NANOS_NWM_MODE) && !defined(NANOS_SINGLE_APP)
    /* Games switch physical displays. NWM only changes the active client,
     * so capturing its compositor on each window change would be wasted. */
    const int owner = previous_display;
    if (!fb_backing_ready)
    {
        return;
    }

    if (!valid_foreground_index(owner) || fb_state[owner] != FB_ON_SCREEN)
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
    fb_state[owner] = FB_BACKING_VALID;
#else
    /*
     * Non-NEMU platforms do not have the hidden capture command. They keep eager
     * backing semantics on foreground writes, so a stale backing should not be
     * created there; clearing it here prevents an impossible capture from leaving
     * the process permanently unrestorable if a future platform path marks it.
     */
    fb_state[owner] = FB_BACKING_VALID;
#endif
#endif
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

    prepare_fb_backing(owner);
    io_write(AM_GPU_FBDRAW, 0, 0, fb_backing[owner], fb_screen_w, fb_screen_h, true);

#if NEMU_LAZY_FB_CAPTURE
    fb_set_cursor(fb_cursor[owner]);
#endif
}

static bool valid_group(int group)
{
    return group >= 0 && group < MAX_NR_PROC;
}

static void audio_program(const AudioConfig *config)
{
    /* Reapplying even an identical format flushes NEMU's ring under its
     * audio lock. This also silences a switch to an unconfigured group. */
    io_write(AM_AUDIO_CTRL, .freq = config->freq, .channels = config->channels, .samples = config->samples);
}

static void audio_switch(int old_group, int new_group)
{
    if (old_group == new_group)
        return;

    AudioEndpoint *old = valid_group(old_group) ? &audio_state[old_group] : NULL;
    AudioEndpoint *next = valid_group(new_group) ? &audio_state[new_group] : NULL;

    if (old && old->config.freq)
    {
        old->queued_millionths = (uint64_t)io_read(AM_AUDIO_STATUS).count * 1000000;
        old->updated_us = io_read(AM_TIMER_UPTIME).us;
    }

    if (next && next->config.freq)
    {
        /* Background samples are consumed virtually and never replayed. */
        next->queued_millionths = 0;
        audio_program(&next->config);
    }
    else if (old && old->config.freq)
    {
        audio_program(&old->config);
    }
}

enum
{
    INPUT_BUDGET = 16,
    INPUT_CAPACITY = 128,
    MOUSE_BUTTONS = 3
};

typedef struct
{
    AM_INPUT_KEYBRD_T keys[INPUT_CAPACITY];
    AM_INPUT_MOUSE_T mice[INPUT_CAPACITY];
    unsigned key_head, key_count;
    unsigned mouse_head, mouse_count;
} InputQueue;

static InputQueue input[NR_FOREGROUND_PROC];

/* A physical key has only one recipient. A focus change releases that
 * recipient and suppresses any hardware auto-repeat until the real key-up. */
static enum { KEY_FREE, KEY_HELD, KEY_SUPPRESSED } key_state[LENGTH(keyname)];

static unsigned held_keys;
static int held_buttons;
static AM_INPUT_MOUSE_T pointer;

static void queue_key(InputQueue *queue, AM_INPUT_KEYBRD_T key)
{
    assert(queue->key_count < INPUT_CAPACITY);
    queue->keys[(queue->key_head + queue->key_count) % INPUT_CAPACITY] = key;
    ++queue->key_count;
}

static void route_key(AM_INPUT_KEYBRD_T key)
{
    const unsigned code = key.keycode;
    if (code >= LENGTH(keyname))
        return;

#if !defined(NANOS_NWM_MODE) && !defined(NANOS_SINGLE_APP)
    /* Consume both hotkey edges even when a game has already exited. */
    if (code >= AM_KEY_F1 && code < AM_KEY_F1 + NR_FOREGROUND_PROC)
    {
        if (key.keydown)
            switch_fg_pcb(code - AM_KEY_F1);

        return;
    }
#endif

    const int owner = foreground_pcb_index();
    if (!valid_foreground_index(owner))
        return;

    InputQueue *queue = &input[owner];
    if (!key.keydown)
    {
        if (key_state[code] == KEY_HELD)
        {
            --held_keys;
            queue_key(queue, key);
        }

        key_state[code] = KEY_FREE;
        return;
    }

    /* Reserve one future release for each accepted press. Even a full
     * queue of repeated keydowns cannot leave the application stuck. */
    const bool initial = key_state[code] == KEY_FREE;
    if (key_state[code] == KEY_SUPPRESSED || queue->key_count + held_keys + initial >= INPUT_CAPACITY)
        return;

    held_keys += initial;
    key_state[code] = KEY_HELD;
    queue_key(queue, key);
}

static void queue_mouse(InputQueue *queue, AM_INPUT_MOUSE_T mouse)
{
    mouse.buttons = held_buttons;

    if (mouse.type == AM_MOUSE_MOVE && queue->mouse_count)
    {
        const unsigned tail = (queue->mouse_head + queue->mouse_count - 1) % INPUT_CAPACITY;
        if (queue->mice[tail].type == AM_MOUSE_MOVE)
        {
            queue->mice[tail] = mouse;
            return;
        }
    }

    assert(queue->mouse_count < INPUT_CAPACITY);
    queue->mice[(queue->mouse_head + queue->mouse_count) % INPUT_CAPACITY] = mouse;
    ++queue->mouse_count;
}

static void route_mouse(AM_INPUT_MOUSE_T mouse)
{
    const int owner = foreground_pcb_index();
    if (!valid_foreground_index(owner))
        return;

    InputQueue *queue = &input[owner];
    pointer = mouse;

    /* Keep room for each captured button's release, including synthetic
     * releases when focus changes during a drag. */
    if (mouse.type != AM_MOUSE_BUTTON_UP && queue->mouse_count >= INPUT_CAPACITY - MOUSE_BUTTONS)
        return;

    if (mouse.type == AM_MOUSE_BUTTON_DOWN || mouse.type == AM_MOUSE_BUTTON_UP)
    {
        if (mouse.button < AM_MOUSE_BUTTON_LEFT || mouse.button > AM_MOUSE_BUTTON_RIGHT)
            return;

        const int mask = 1 << (mouse.button - 1);
        if (mouse.type == AM_MOUSE_BUTTON_DOWN)
            held_buttons |= mask;
        else if (held_buttons & mask)
            held_buttons &= ~mask;
        else
            return;
    }

    queue_mouse(queue, mouse);
}

static void release_input(InputQueue *queue)
{
    for (unsigned code = 1; code < LENGTH(keyname); ++code)
    {
        if (key_state[code] == KEY_HELD)
        {
            queue_key(queue, (AM_INPUT_KEYBRD_T){.keycode = code});
            key_state[code] = KEY_SUPPRESSED;
        }
    }

    held_keys = 0;

    for (int button = AM_MOUSE_BUTTON_LEFT; button <= AM_MOUSE_BUTTON_RIGHT; ++button)
    {
        const int mask = 1 << (button - 1);
        if (held_buttons & mask)
        {
            held_buttons &= ~mask;
            pointer.type = AM_MOUSE_BUTTON_UP;
            pointer.button = button;
            queue_mouse(queue, pointer);
        }
    }
}

void device_note_foreground_switch(void)
{
    if (previous_display != foreground_pcb_index())
    {
        if (valid_foreground_index(previous_display))
            release_input(&input[previous_display]);

        fb_restore_foreground();
    }

    audio_switch(previous_group, foreground_group_id());
}

void device_release_group(int group, int display)
{
    if (valid_group(group))
    {
        assert(audio_state[group].opens == 0);
        audio_state[group] = (AudioEndpoint){0};
    }

    if (valid_foreground_index(display))
    {
        InputQueue *queue = &input[display];
        queue->key_head = queue->key_count = 0;
        queue->mouse_head = queue->mouse_count = 0;
        fb_state[display] = FB_DISCARDED;
#if NEMU_LAZY_FB_CAPTURE
        fb_cursor[display] = FRAMEBUFFER_CURSOR_DEFAULT;
#endif
    }
}

void device_poll(void)
{
    for (unsigned i = 0; i < INPUT_BUDGET; ++i)
    {
        AM_INPUT_KEYBRD_T key = io_read(AM_INPUT_KEYBRD);
        if (key.keycode != AM_KEY_NONE)
            route_key(key);

        AM_INPUT_MOUSE_T mouse = io_read(AM_INPUT_MOUSE);
        if (mouse.type != AM_MOUSE_NONE)
            route_mouse(mouse);

        if (key.keycode == AM_KEY_NONE && mouse.type == AM_MOUSE_NONE)
            break;
    }
}

bool device_input_pending(int display, bool mouse)
{
    if (!valid_foreground_index(display))
        return false;

    return mouse ? input[display].mouse_count != 0 : input[display].key_count != 0;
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

    const int owner = current_pcb_index();
    if (!device_input_pending(owner, false))
        device_poll();

    if (!device_input_pending(owner, false))
        return 0;

    InputQueue *queue = &input[owner];
    AM_INPUT_KEYBRD_T keyboard = queue->keys[queue->key_head];
    queue->key_head = (queue->key_head + 1) % INPUT_CAPACITY;
    --queue->key_count;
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

    const int owner = current_pcb_index();
    if (!device_input_pending(owner, true))
        device_poll();

    if (!device_input_pending(owner, true))
        return 0;

    InputQueue *queue = &input[owner];
    AM_INPUT_MOUSE_T mouse = queue->mice[queue->mouse_head];
    queue->mouse_head = (queue->mouse_head + 1) % INPUT_CAPACITY;
    --queue->mouse_count;
    char event[64];
    const size_t event_len = format_mouse_event(event, sizeof(event), mouse);

    if (event_len == 0)
    {
        return 0;
    }

    return copy_event_record(buf, len, event, event_len);
}

static bool has_uart;

int device_serial_events(void)
{
    if (!has_uart)
        return POLLHUP;

    const AM_UART_STATUS_T status = io_read(AM_UART_STATUS);
    return (status.readable ? POLLIN : 0) | (status.eof ? POLLHUP : 0) | (status.error ? POLLERR : 0);
}

size_t serial_read(void *buf, size_t offset, size_t len)
{
    (void)offset;
    uint8_t *bytes = buf;
    size_t count = 0;

    /* The trap path serialises readers. Only consume RX after a positive
     * status check, as every byte value (including 0xff) is valid input. */
    while (count < len)
    {
        const int events = device_serial_events();
        if (!(events & POLLIN))
        {
            if (count)
                break;

            if (events & POLLERR)
                return (size_t)-FS_EIO;

            return events & POLLHUP ? 0 : (size_t)-FS_EAGAIN;
        }

        bytes[count++] = (uint8_t)io_read(AM_UART_RX).data;
    }

    return count;
}

size_t serial_write(const void *buf, size_t offset, size_t len)
{
    (void)offset;
    if (len == 0)
        return 0;

    size_t written = putbuf(buf, len);
    return written ? written : (size_t)-FS_EIO;
}

int framebuffer_ioctl(unsigned long request, void *argument)
{
#if NEMU_LAZY_FB_CAPTURE
    if (request == FRAMEBUFFER_SET_CURSOR)
    {
        uint32_t shape;
        if (!user_buffer_valid((uintptr_t)argument, sizeof(shape), MMAP_READ))
            return -FS_EFAULT;

        memcpy(&shape, argument, sizeof(shape));

        if (shape >= FRAMEBUFFER_CURSOR_COUNT)
        {
            return -FS_EINVAL;
        }

        const int owner = current_pcb_index();

        if (!valid_foreground_index(owner))
            return -FS_EACCES;

        fb_cursor[owner] = shape;
        if (owns_display(owner))
        {
            fb_set_cursor(shape);
        }

        return 0;
    }
#endif

    if (request != FRAMEBUFFER_GET_INFO)
        return -FS_ENOTTY;

    const FramebufferInfo info = {.width = fb_screen_w, .height = fb_screen_h};
    if (!user_buffer_valid((uintptr_t)argument, sizeof(info), MMAP_WRITE))
        return -FS_EFAULT;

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

    if (!buf)
        return (size_t)-FS_EFAULT;

    const size_t size = framebuffer_size();
    if (offset % sizeof(uint32_t) != 0 || len % sizeof(uint32_t) != 0 ||
        offset > size || len > size - offset)
        return (size_t)-FS_EINVAL;

    const int owner = current_pcb_index();

    if (!valid_foreground_index(owner))
        return (size_t)-FS_EACCES;

    if (!owns_display(owner))
        return update_fb_backing(owner, buf, offset, len);

    draw_framebuffer(buf, offset, len);

#if NEMU_LAZY_FB_CAPTURE
    /*
     * Do not copy foreground frames into the private backing store on NEMU. The
     * AM_GPU_FBDRAW path has already presented the frame to the physical display,
     * which remains the hot backing until this app is switched away and captured.
     */
    fb_state[owner] = FB_ON_SCREEN;
    return len;
#else
    /*
     * Conservative fallback: without the NEMU capture register, keep the old
     * eager backing behaviour so a later restore still has current pixels.
     */
    return update_fb_backing(owner, buf, offset, len);
#endif
}

int audio_acquire(int flags)
{
    const int group = current_group_id();
    if ((flags & FS_O_ACCMODE) != FS_O_RDWR || !valid_group(group))
        return -FS_EINVAL;

    ++audio_state[group].opens;
    return 0;
}

void audio_release(void)
{
    const int group = current_group_id();
    assert(valid_group(group));
    AudioEndpoint *endpoint = &audio_state[group];
    assert(endpoint->opens > 0);

    if (--endpoint->opens)
        return;

    if (endpoint->config.freq && group == foreground_group_id())
        audio_program(&endpoint->config);

    *endpoint = (AudioEndpoint){0};
}

int audio_ioctl(unsigned long request, void *argument)
{
    if (request != AUDIO_SET_CONFIG)
        return -FS_ENOTTY;

    if (!user_buffer_valid((uintptr_t)argument, sizeof(AudioConfig), MMAP_READ))
        return -FS_EFAULT;

    /* Take one aligned copy before validating or changing the live stream. */
    const int group = current_group_id();
    AudioConfig config;
    memcpy(&config, argument, sizeof(config));
    if (!valid_group(group) || !audio_config_valid(&config))
        return -FS_EINVAL;

    AudioEndpoint *endpoint = &audio_state[group];
    endpoint->config = config;
    endpoint->updated_us = io_read(AM_TIMER_UPTIME).us;
    endpoint->queued_millionths = 0;

    if (group == foreground_group_id())
        audio_program(&config);

    return 0;
}

static int audio_free_bytes(int group)
{
    const int capacity = io_read(AM_AUDIO_CONFIG).bufsize;
    AudioEndpoint *endpoint = &audio_state[group];
    if (!endpoint->config.freq)
        return capacity;

    if (group == foreground_group_id())
    {
        const int used = io_read(AM_AUDIO_STATUS).count;
        return used >= capacity ? 0 : capacity - used;
    }

    /* Virtual streams require no PCM storage. Measure elapsed time lazily
     * on a query or write, retaining sub-byte progress across short polls.
     * Compare before multiplying so even a very long idle cannot wrap. */
    const uint64_t now = io_read(AM_TIMER_UPTIME).us;
    if (now > endpoint->updated_us)
    {
        const uint64_t elapsed = now - endpoint->updated_us;
        const uint64_t rate = (uint64_t)endpoint->config.freq * endpoint->config.channels * sizeof(int16_t);
        uint64_t pending = endpoint->queued_millionths;
        endpoint->queued_millionths = elapsed > pending / rate ? 0 : pending - elapsed * rate;
        endpoint->updated_us = now;
    }

    const int used = (int)((endpoint->queued_millionths + 999999) / 1000000);
    return used >= capacity ? 0 : capacity - used;
}

bool device_audio_writable(int group)
{
    return valid_group(group) && audio_state[group].config.freq && audio_free_bytes(group) > 0;
}

size_t audio_read(void *buf, size_t offset, size_t len)
{
    (void)offset;
    if (len == 0)
        return 0;

    const int group = current_group_id();
    if (!valid_group(group))
        return (size_t)-FS_EINVAL;

    int32_t available = audio_free_bytes(group);
    size_t count = len < sizeof(available) ? len : sizeof(available);
    memcpy(buf, &available, count);
    return count;
}

size_t audio_write(const void *buf, size_t offset, size_t len)
{
    (void)offset;
    if (len == 0)
        return 0;

    const int group = current_group_id();
    if (!valid_group(group) || !audio_state[group].config.freq)
        return (size_t)-FS_EINVAL;

    if (group != foreground_group_id())
    {
        size_t available = audio_free_bytes(group);
        if (available == 0)
            return (size_t)-FS_EAGAIN;

        size_t count = len < available ? len : available;
        audio_state[group].queued_millionths += (uint64_t)count * 1000000;
        return count;
    }

    uint8_t *start = (uint8_t *)buf;
#if defined(__ISA_MIPS32__) && defined(NANOS_INIT_MIPS32_PA4)
    /* A bulk MMIO read cannot trigger a MIPS software TLB refill. Submit
     * the direct-mapped backing page, stopping at each user page boundary
     * because successive virtual pages may be physically discontiguous. */
    if (current != NULL && current->as.ptr != NULL)
    {
        const uintptr_t address = (uintptr_t)start;
        uint8_t *page = nanos_pagewalk_lookup_page(current->as.ptr, address);
        if (page == NULL)
            return (size_t)-FS_EFAULT;

        const size_t in_page = address & (PGSIZE - 1);
        if (len > PGSIZE - in_page)
            len = PGSIZE - in_page;

        start = page + in_page;
    }
#endif

#if defined(__PLATFORM_NEMU)
    AM_AUDIO_TRY_PLAY_T request = {.buf = {.start = start, .end = start + len}};
    ioe_write(AM_AUDIO_TRY_PLAY, &request);
    return request.written ? request.written : (size_t)-FS_EAGAIN;
#else
    const size_t available = audio_free_bytes(group);
    if (available == 0)
        return (size_t)-FS_EAGAIN;

    if (len > available)
        len = available;

    Area samples = {.start = start, .end = start + len};
    io_write(AM_AUDIO_PLAY, samples);
    return len;
#endif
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

    const int access = request == SYNTH_GET_PENDING ? MMAP_WRITE : MMAP_READ;
    if (!user_buffer_valid((uintptr_t)argument, sizeof(uint32_t), access))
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
    has_uart = io_read(AM_UART_CONFIG).present;
    init_fb_backing();
}
