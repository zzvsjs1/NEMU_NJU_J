#include <assert.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Use the real device callbacks and AM register layouts with a deterministic
 * clock, display and input source. No host SDL device is needed. */
#define __COMMON_H__
#define __MEMORY_H__
#define __DEBUG_H__
#define __PROC_H__
#define __PLATFORM_NEMU
#define __ARCH_RISCV32_NEMU
#define ARCH_H "stdint.h"
#define NEMU_PLATFORM_CONSTANTS_ONLY
#define Log(...) printf(__VA_ARGS__)
#include <am.h>
#undef static_assert
#include <klib-macros.h>
#include <nemu.h>

enum
{
    NR_FOREGROUND_PROC = 5,
    MAX_NR_PROC = 20,
    WIDTH = 4,
    HEIGHT = 3,
    CAPACITY = 64
};

static uint32_t control[8], screen[HEIGHT][WIDTH];
static uint8_t pages[NR_FOREGROUND_PROC][PGSIZE] __attribute__((aligned(PGSIZE)));
static unsigned allocated, captures, draws, controls;
static int owner, focus, group, audio_focus;
static unsigned queued, frequency, occupancy_reads;
static void *rejected_buffer;
static size_t checked_bytes;
static int checked_access;
static unsigned buffer_checks;
static uint64_t now_us;
static AM_INPUT_KEYBRD_T keys[512];
static AM_INPUT_MOUSE_T mice[512];
static unsigned next_key, key_count, next_mouse, mouse_count;
static const uint8_t serial_input[] = {0xff, 0, '\n', 'a', 'b'};
static size_t serial_head, serial_end;
static bool serial_eof, serial_error;
static uint8_t serial_output[CAPACITY];
static size_t serial_output_size, serial_submissions;

#undef VGACTL_ADDR
#define VGACTL_ADDR ((uintptr_t)control)

int current_pcb_index(void)
{
    return owner;
}

int foreground_pcb_index(void)
{
    return focus;
}

int current_group_id(void)
{
    return group;
}

int foreground_group_id(void)
{
    return audio_focus;
}

bool switch_fg_pcb(int index);

bool user_buffer_valid(uintptr_t address, size_t length, int protection)
{
    ++buffer_checks;
    checked_bytes = length;
    checked_access = protection;
    return address && address != (uintptr_t)rejected_buffer;
}

void *new_page(size_t count)
{
    assert(count == 1 && allocated < NR_FOREGROUND_PROC);
    return pages[allocated++];
}

void putch(char ch)
{
    putchar(ch);
}

/* Exercise the NEMU submit path too, including its MMIO space check. */
static uint32_t inl(uintptr_t address);
static void outl(uintptr_t address, uint32_t value);

#include "../../../abstract-machine/am/src/platform/nemu/ioe/audio.c"

static uint32_t inl(uintptr_t address)
{
    if (address == AUDIO_SBUF_SIZE_ADDR)
        return CAPACITY;

    assert(address == AUDIO_COUNT_ADDR);
    assert(++occupancy_reads < 100 && "audio submission spun on a full ring");
    return queued;
}

static void outl(uintptr_t address, uint32_t value)
{
    static uint32_t length;

    if (address == AUDIO_BULK_LEN_ADDR)
        length = value;
    else if (address == AUDIO_BULK_CMD_ADDR)
    {
        assert(value == AUDIO_BULK_CMD_APPEND && length > 0 && length <= CAPACITY - queued);
        queued += length;
    }
    else
        assert(address == AUDIO_BULK_SRC_ADDR);
}

#include "../../src/device.c"

bool ioe_init(void)
{
    return true;
}

void ioe_read(int reg, void *data)
{
    switch (reg)
    {
    case AM_UART_CONFIG:
        *(AM_UART_CONFIG_T *)data = (AM_UART_CONFIG_T){.present = true};
        break;
    case AM_UART_STATUS:
        *(AM_UART_STATUS_T *)data = (AM_UART_STATUS_T){.readable = serial_head < serial_end, .eof = serial_eof, .error = serial_error};
        break;
    case AM_UART_RX:
        assert(serial_head < serial_end);
        *(AM_UART_RX_T *)data = (AM_UART_RX_T){.data = (char)serial_input[serial_head++]};
        break;
    case AM_GPU_CONFIG:
        *(AM_GPU_CONFIG_T *)data = (AM_GPU_CONFIG_T){.present = true, .width = WIDTH, .height = HEIGHT};
        break;
    case AM_INPUT_KEYBRD:
        *(AM_INPUT_KEYBRD_T *)data = next_key < key_count ? keys[next_key++] : (AM_INPUT_KEYBRD_T){0};
        break;
    case AM_INPUT_MOUSE:
        *(AM_INPUT_MOUSE_T *)data = next_mouse < mouse_count ? mice[next_mouse++] : (AM_INPUT_MOUSE_T){0};
        break;
    case AM_TIMER_UPTIME:
        *(AM_TIMER_UPTIME_T *)data = (AM_TIMER_UPTIME_T){.us = now_us};
        break;
    case AM_AUDIO_CONFIG:
        *(AM_AUDIO_CONFIG_T *)data = (AM_AUDIO_CONFIG_T){.present = true, .bufsize = CAPACITY};
        break;
    case AM_AUDIO_STATUS:
        *(AM_AUDIO_STATUS_T *)data = (AM_AUDIO_STATUS_T){.count = queued};
        break;
    default:
        assert(0);
    }
}

size_t putbuf(const void *data, size_t size)
{
    const size_t available = sizeof(serial_output) - serial_output_size;
    size_t written = size < available ? size : available;
    memcpy(serial_output + serial_output_size, data, written);
    serial_output_size += written;
    ++serial_submissions;
    return written;
}

void ioe_write(int reg, void *data)
{
    if (reg == AM_GPU_FBDRAW)
    {
        const AM_GPU_FBDRAW_T *draw = data;
        ++draws;

        for (int row = 0; row < draw->h; ++row)
            memcpy(&screen[draw->y + row][draw->x], (uint32_t *)draw->pixels + row * draw->w, draw->w * sizeof(uint32_t));

        return;
    }

    if (reg == AM_AUDIO_CTRL)
    {
        ++controls;
        queued = 0;
        frequency = ((AM_AUDIO_CTRL_T *)data)->freq;
        return;
    }

    if (reg == AM_AUDIO_TRY_PLAY)
    {
        __am_audio_try_play(data);
        return;
    }

    assert(0);
}

static void change_focus(int display, int audio)
{
    device_capture_foreground_before_switch();
    if (control[NEMU_VGACTL_CAPTURE_CMD])
    {
        assert(control[NEMU_VGACTL_CAPTURE_CMD] == NEMU_VGACTL_CAPTURE_CMD_COPY);
        memcpy((void *)(uintptr_t)control[NEMU_VGACTL_CAPTURE_DST], screen, sizeof(screen));
        control[NEMU_VGACTL_CAPTURE_CMD] = 0;
        ++captures;
    }

    focus = display;
    audio_focus = audio;
    device_note_foreground_switch();
}

bool switch_fg_pcb(int index)
{
    if (index == focus)
        return false;

    change_focus(index, index);
    return true;
}

static void test_serial_input(void)
{
    uint8_t data[4] = {0};
    assert(device_serial_events() == 0);
    assert(serial_read(data, 0, sizeof(data)) == (size_t)-FS_EAGAIN);

    serial_end = 3;
    assert(serial_read(NULL, 0, 0) == 0);
    assert(device_serial_events() == POLLIN);
    assert(serial_read(data, 0, 1) == 1 && data[0] == 0xff);
    assert(serial_read(data, 0, sizeof(data)) == 2 && data[0] == 0 && data[1] == '\n');
    assert(device_serial_events() == 0);

    /* Read buffered bytes before reporting a terminal condition. */
    serial_end = 4;
    serial_eof = true;
    assert(device_serial_events() == (POLLIN | POLLHUP));
    assert(serial_read(data, 0, sizeof(data)) == 1 && data[0] == 'a');
    assert(device_serial_events() == POLLHUP && serial_read(data, 0, 1) == 0);

    serial_end = 5;
    serial_eof = false;
    serial_error = true;
    assert(device_serial_events() == (POLLIN | POLLERR));
    assert(serial_read(data, 0, sizeof(data)) == 1 && data[0] == 'b');
    assert(device_serial_events() == POLLERR && serial_read(data, 0, 1) == (size_t)-FS_EIO);
    assert(serial_read(NULL, 0, 0) == 0);
}

static void test_serial_output(void)
{
    const uint8_t bytes[] = {'x', 0, 0xff, '\n'};
    assert(serial_write(NULL, 0, 0) == 0 && serial_submissions == 0);
    assert(serial_write(bytes, 0, sizeof(bytes)) == sizeof(bytes));
    assert(serial_submissions == 1 && !memcmp(serial_output, bytes, sizeof(bytes)));

    serial_output_size = sizeof(serial_output) - 2;
    assert(serial_write(bytes, 0, sizeof(bytes)) == 2);
    assert(!memcmp(serial_output + sizeof(serial_output) - 2, bytes, 2));
    assert(serial_write(bytes, 0, 1) == (size_t)-FS_EIO);
}

static void test_input(void)
{
    char data[64];
    keys[key_count++] = (AM_INPUT_KEYBRD_T){.keycode = AM_KEY_A, .keydown = true};
    mice[mouse_count++] = (AM_INPUT_MOUSE_T){.type = AM_MOUSE_BUTTON_DOWN, .button = AM_MOUSE_BUTTON_LEFT, .buttons = 1, .x = 3, .y = 2};
    owner = 1;
    assert(keyboard_read(data, 0, sizeof(data)) == 0);
    assert(mouse_read(data, 0, sizeof(data)) == 0);
    owner = 0;
    assert(keyboard_read(data, 0, sizeof(data)) == 5 && !memcmp(data, "kd A\n", 5));
    assert(mouse_read(data, 0, sizeof(data)) == 14 && !memcmp(data, "md LEFT 3 2 1\n", 14));

    /* A timer tick must switch even if neither process is reading input.
     * Release the old target's held state before routing any fresh input. */
    keys[key_count++] = (AM_INPUT_KEYBRD_T){.keycode = AM_KEY_F5, .keydown = true};
    keys[key_count++] = (AM_INPUT_KEYBRD_T){.keycode = AM_KEY_F5};
    keys[key_count++] = (AM_INPUT_KEYBRD_T){.keycode = AM_KEY_A};
    keys[key_count++] = (AM_INPUT_KEYBRD_T){.keycode = AM_KEY_B, .keydown = true};
    mice[mouse_count++] = (AM_INPUT_MOUSE_T){.type = AM_MOUSE_BUTTON_UP, .button = AM_MOUSE_BUTTON_LEFT, .x = 2, .y = 1};
    device_poll();
    assert(focus == 4 && device_input_pending(0, false) && device_input_pending(0, true));
    assert(keyboard_read(data, 0, sizeof(data)) == 5 && !memcmp(data, "ku A\n", 5));
    assert(mouse_read(data, 0, sizeof(data)) == 14 && !memcmp(data, "mu LEFT 3 2 0\n", 14));
    assert(keyboard_read(data, 0, sizeof(data)) == 0 && mouse_read(data, 0, sizeof(data)) == 0);
    owner = 4;
    assert(!device_input_pending(4, true) && device_input_pending(4, false));
    assert(keyboard_read(data, 0, 0) == 0 && device_input_pending(4, false));
    assert(keyboard_read(data, 0, 4) == 4 && !memcmp(data, "kd B", 4));
    assert(!device_input_pending(4, false));

    /* A repeat flood must be bounded per tick and leave space for key-up. */
    for (int i = 0; i < 400; ++i)
        keys[key_count++] = (AM_INPUT_KEYBRD_T){.keycode = AM_KEY_B, .keydown = true};

    keys[key_count++] = (AM_INPUT_KEYBRD_T){.keycode = AM_KEY_B};
    device_poll();
    assert(next_key < key_count);

    while (next_key < key_count)
        device_poll();

    while (device_input_pending(4, false))
        assert(keyboard_read(data, 0, sizeof(data)) == 5);

    assert(!memcmp(data, "ku B\n", 5));
    keys[key_count++] = (AM_INPUT_KEYBRD_T){.keycode = AM_KEY_C, .keydown = true};
    device_poll();
    change_focus(0, 0);
    device_release_group(4, 4);
    assert(!device_input_pending(4, false));
}

static void test_framebuffer(void)
{
    static uint32_t pixels[WIDTH * HEIGHT] __attribute__((aligned(16))) = {1, 2, 3, 4, 5, 6};
    assert(framebuffer_write(pixels, 0, sizeof(pixels)) == sizeof(pixels));
    assert(screen[1][1] == 6 && draws == 1 && captures == 0);
    assert(!memcmp(pages[0], (uint8_t[sizeof(screen)]){0}, sizeof(screen)));

    owner = 1;
    assert((intptr_t)framebuffer_write(NULL, 0, 4) == -FS_EFAULT);
    assert(framebuffer_write(pixels, 12, 12) == 12);
    /* A legacy device leaves unknown commands untouched. Nanos must then
     * fall back to updating the same backing bytes itself. */
    assert(control[NEMU_VGACTL_BLIT_CMD] == NEMU_VGACTL_BLIT_CMD_BACKING);
    assert(control[NEMU_VGACTL_BLIT_POS] == (uintptr_t)pages[1] + 12);
    assert(control[NEMU_VGACTL_BLIT_SIZE] == 12);
    assert(screen[1][1] == 6 && draws == 1 && captures == 0);
    change_focus(1, 1);
    assert(screen[0][0] == 0 && screen[0][3] == 1 && screen[1][0] == 2 && screen[1][1] == 3);
    assert(draws == 2 && captures == 1);

    owner = 0;
    assert(framebuffer_write(pixels, 4, 4) == 4);
    change_focus(0, 0);
    assert(screen[0][0] == 1 && screen[0][1] == 1 && screen[1][1] == 6);
    assert(draws == 3 && captures == 1);

    owner = -1;
    assert((intptr_t)framebuffer_write(pixels, 0, sizeof(pixels)) == -FS_EACCES);
    assert(screen[0][1] == 1 && draws == 3);
    device_release_group(1, 1);
    /* Exit invalidates the old screen in constant time. Its backing pages
     * remain private until a future restore establishes a clean display. */
    assert(!memcmp(pages[1] + 12, pixels, 12));
    change_focus(1, 1);
    assert(!memcmp(screen, (uint8_t[sizeof(screen)]){0}, sizeof(screen)));

    /* Reusing a retired display for a partial background write must also
     * discard every untouched pixel belonging to the old application. */
    device_release_group(0, 0);
    owner = 0;
    assert(framebuffer_write(pixels, 4, 4) == 4);
    change_focus(0, 0);
    uint32_t expected[WIDTH * HEIGHT] = {[1] = 1};
    assert(!memcmp(screen, expected, sizeof(expected)));
}

static void test_ioctl(void)
{
    /* A valid host address that the mock kernel denies catches accidental
     * dereferences without relying on a host segmentation fault. */
    union
    {
        AudioConfig config;
        FramebufferInfo info;
        uint32_t word;
    } argument = {0};

    rejected_buffer = &argument;

    assert(framebuffer_ioctl(0, &argument) == -FS_ENOTTY);
    assert(audio_ioctl(0, &argument) == -FS_ENOTTY);
    assert(synth_ioctl(SYNTH_MODEL_SC55, 0, &argument) == -FS_ENOTTY);
    assert(buffer_checks == 0);

    assert(framebuffer_ioctl(FRAMEBUFFER_GET_INFO, &argument) == -FS_EFAULT);
    assert(checked_bytes == sizeof(FramebufferInfo) && checked_access == MMAP_WRITE && argument.info.width == 0);
    assert(framebuffer_ioctl(FRAMEBUFFER_SET_CURSOR, &argument) == -FS_EFAULT);
    assert(checked_bytes == sizeof(uint32_t) && checked_access == MMAP_READ);
    assert(audio_ioctl(AUDIO_SET_CONFIG, &argument) == -FS_EFAULT);
    assert(checked_bytes == sizeof(AudioConfig) && checked_access == MMAP_READ);
    assert(synth_ioctl(SYNTH_MODEL_SC55, SYNTH_SET_SAMPLE_RATE, &argument) == -FS_EFAULT);
    assert(checked_bytes == sizeof(uint32_t) && checked_access == MMAP_READ);
    assert(synth_ioctl(SYNTH_MODEL_SC55, SYNTH_SET_PORT, &argument) == -FS_EFAULT);
    assert(checked_bytes == sizeof(uint32_t) && checked_access == MMAP_READ);
    assert(synth_ioctl(SYNTH_MODEL_SC55, SYNTH_GET_PENDING, &argument) == -FS_EFAULT);
    assert(checked_bytes == sizeof(uint32_t) && checked_access == MMAP_WRITE && buffer_checks == 6);
}

static int free_bytes(void)
{
    int32_t value;
    assert(audio_read(&value, 0, sizeof(value)) == sizeof(value));
    return value;
}

static void test_audio(void)
{
    AudioConfig stereo = {.freq = 44100, .channels = 2, .samples = 128};
    AudioConfig mono = {.freq = 8000, .channels = 1, .samples = 32};
    uint8_t samples[128] = {0};
    assert(audio_acquire(FS_O_WRONLY) == -FS_EINVAL);
    assert(audio_acquire(FS_O_RDWR) == 0 && free_bytes() == CAPACITY);
    assert((intptr_t)audio_write(samples, 0, 1) == -FS_EINVAL);
    assert(audio_ioctl(AUDIO_SET_CONFIG, &stereo) == 0 && frequency == 44100);
    assert(audio_write(samples, 0, 62) == 62 && queued == 62);
    assert(audio_write(samples, 0, 9) == 2 && queued == CAPACITY);
    assert((intptr_t)audio_write(samples, 0, 1) == -FS_EAGAIN && !device_audio_writable(0));

    group = 8;
    owner = -1;
    assert(audio_acquire(FS_O_RDWR) == 0 && free_bytes() == CAPACITY);
    assert(audio_ioctl(AUDIO_SET_CONFIG, &mono) == 0);
    assert(controls == 1 && frequency == 44100);
    assert(audio_write(samples, 0, sizeof(samples)) == CAPACITY && queued == CAPACITY);
    assert((intptr_t)audio_write(samples, 0, 1) == -FS_EAGAIN && !device_audio_writable(8));

    /* Eight thousand mono S16 frames/s drain sixteen bytes per millisecond.
     * Frequent observations must preserve fractional consumption. */
    for (int i = 0; i < 100; ++i)
    {
        now_us += 10;
        free_bytes();
    }

    assert(free_bytes() == 16 && device_audio_writable(8));
    assert(audio_write(samples, 0, 32) == 16 && free_bytes() == 0);
    assert(queued == CAPACITY);

    /* NWM changes audio focus while retaining the manager's physical screen. */
    change_focus(0, 8);
    assert(draws == 0 && captures == 0);
    assert(frequency == 8000 && queued == 0 && free_bytes() == CAPACITY);
    assert(audio_write(samples, 0, 8) == 8 && queued == 8);
    assert(audio_acquire(FS_O_RDWR | FS_O_NONBLOCK) == 0 && free_bytes() == 56);
    audio_release();
    assert(queued == 8 && free_bytes() == 56);

    group = 0;
    assert(free_bytes() == 0);
    now_us += 250;
    assert(free_bytes() == 44 && queued == 8);
    now_us = UINT64_MAX - 1;
    assert(free_bytes() == CAPACITY);
    change_focus(0, 0);
    assert(frequency == 44100 && queued == 0);
    assert(audio_write(samples, 0, 8) == 8 && queued == 8);
    audio_release();
    assert(queued == 0);
    assert(audio_acquire(FS_O_RDWR) == 0);
    assert((intptr_t)audio_write(samples, 0, 1) == -FS_EINVAL);
    audio_release();

    group = 8;
    change_focus(0, 8);
    assert(frequency == 8000 && audio_write(samples, 0, 2) == 2);
    change_focus(0, 2);
    assert(queued == 0);
    audio_release();
    device_release_group(8, -1);
    assert(audio_acquire(FS_O_RDWR) == 0 && (intptr_t)audio_write(samples, 0, 1) == -FS_EINVAL);
    audio_release();
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    init_device();

    if (!strcmp(argv[1], "framebuffer"))
        test_framebuffer();
    else if (!strcmp(argv[1], "input"))
    {
        test_input();
        test_serial_input();
        test_serial_output();
    }
    else if (!strcmp(argv[1], "audio"))
        test_audio();
    else if (!strcmp(argv[1], "ioctl"))
        test_ioctl();
    else
        assert(0);

    printf("Device %s passed\n", argv[1]);
}
