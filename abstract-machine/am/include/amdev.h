#pragma once

// **MAY SUBJECT TO CHANGE IN THE FUTURE**

// Register IDs index the platform dispatch tables. Rebuild both callers
// and handlers together whenever a register is inserted or renumbered.
#define AM_DEVREG(id, reg, perm, ...) \
    enum \
    { \
        AM_##reg = (id) \
    }; \
    typedef struct \
    { \
        __VA_ARGS__; \
    } AM_##reg##_T;

// A present UART can still report EOF when no input stream is connected.
AM_DEVREG(1, UART_CONFIG, RD, bool present);
AM_DEVREG(2, UART_TX, WR, char data);
// Check STATUS.readable before consuming RX. All 256 byte values are valid,
// including the 0xff returned by some platforms when the queue is empty.
AM_DEVREG(3, UART_RX, RD, char data);
// Status probes leave the next byte available. An idle stream can have
// all flags clear, and buffered data can coexist with EOF or an error.
AM_DEVREG(4, UART_STATUS, RD, bool readable; bool eof; bool error);

AM_DEVREG(5, TIMER_CONFIG, RD, bool present, has_rtc);
AM_DEVREG(6, TIMER_RTC, RD, int year, month, day, hour, minute, second);
AM_DEVREG(7, TIMER_UPTIME, RD, uint64_t us);
AM_DEVREG(8, INPUT_CONFIG, RD, bool present);
AM_DEVREG(9, INPUT_KEYBRD, RD, bool keydown; int keycode);
AM_DEVREG(10, GPU_CONFIG, RD, bool present, has_accel; int width, height, vmemsz);
AM_DEVREG(11, GPU_STATUS, RD, bool ready);
AM_DEVREG(12, GPU_FBDRAW, WR, int x, y; void *pixels; int w, h; bool sync);
AM_DEVREG(13, GPU_MEMCPY, WR, uint32_t dest; void *src; int size);
AM_DEVREG(14, GPU_RENDER, WR, uint32_t root);
AM_DEVREG(15, AUDIO_CONFIG, RD, bool present; int bufsize);
AM_DEVREG(16, AUDIO_CTRL, WR, int freq, channels, samples);
AM_DEVREG(17, AUDIO_STATUS, RD, int count);
AM_DEVREG(18, AUDIO_PLAY, WR, Area buf);
AM_DEVREG(19, DISK_CONFIG, RD, bool present; int blksz, blkcnt);
AM_DEVREG(20, DISK_STATUS, RD, bool ready);
AM_DEVREG(21, DISK_BLKIO, WR, bool write; void *buf; int blkno, blkcnt);
AM_DEVREG(22, NET_CONFIG, RD, bool present);
AM_DEVREG(23, NET_STATUS, RD, int rx_len, tx_len);
AM_DEVREG(24, NET_TX, WR, Area buf);
AM_DEVREG(25, NET_RX, WR, Area buf);

// Local extensions are intentionally exposed only to NEMU, Navy, and native
// compatibility builds. Other platforms should fail at compile time if shared
// code accidentally depends on these non-standard AM registers.
#if defined(__PLATFORM_NEMU) || defined(__NAVY__) || defined(__ISA_NATIVE__)
// NEMU/Navy extension used by local event polling. Native implements a no-event
// compatibility stub for host-side tests.
AM_DEVREG(26, INPUT_MOUSE, RD, int type; int x, y; int button; int buttons; int wheel_x, wheel_y);

// Local wall-clock extension. NEMU and native implement it; other platforms
// should use the standard TIMER_UPTIME path.
AM_DEVREG(27, TIMER_REALTIME, RD, uint64_t us);

enum
{
    AM_MOUSE_NONE = 0,
    AM_MOUSE_MOVE = 1,
    AM_MOUSE_BUTTON_DOWN = 2,
    AM_MOUSE_BUTTON_UP = 3,
    AM_MOUSE_WHEEL = 4,
};

enum
{
    AM_MOUSE_BUTTON_NONE = 0,
    AM_MOUSE_BUTTON_LEFT = 1,
    AM_MOUSE_BUTTON_MIDDLE = 2,
    AM_MOUSE_BUTTON_RIGHT = 3,
    AM_MOUSE_BUTTON_WHEELUP = 4,
    AM_MOUSE_BUTTON_WHEELDOWN = 5,
};

enum
{
    AM_MOUSE_BUTTON_LEFT_MASK = 1 << 0,
    AM_MOUSE_BUTTON_MIDDLE_MASK = 1 << 1,
    AM_MOUSE_BUTTON_RIGHT_MASK = 1 << 2,
};
#endif

#if defined(__PLATFORM_NEMU)
// Each model owns its own receiver and sample clock. A positive rate
// opens that model. Zero releases it. STATUS takes the same model selector
// and returns the pending byte count without advancing either MIDI input.
AM_DEVREG(28, SYNTH_CTRL, WR, uint32_t model; uint32_t sample_rate; bool ok);
AM_DEVREG(29, SYNTH_MIDI, WR, uint32_t model; const void *data; size_t bytes; bool port_b);
AM_DEVREG(30, SYNTH_RENDER, WR, uint32_t model; void *data; size_t bytes);
AM_DEVREG(31, SYNTH_STATUS, WR, uint32_t model; bool ok; uint32_t pending);

// The removable card is independent of AM_DISK. Each request transfers one
// sector synchronously using a caller-owned buffer and reports errors via ok.
#define AM_SDCARD_SECTOR_SIZE 512u
AM_DEVREG(32, SDCARD_CONFIG, RD, uint32_t sectors; bool writable);
AM_DEVREG(33, SDCARD_READ, WR, uint32_t sector; uint32_t *buf; bool ok);
AM_DEVREG(34, SDCARD_WRITE, WR, uint32_t sector; const uint32_t *buf; bool ok);

// A non-blocking alternative to AUDIO_PLAY for a kernel that can deschedule
// writers. A full ring accepts no bytes, reported in written.
AM_DEVREG(35, AUDIO_TRY_PLAY, WR, Area buf; size_t written);

// Emulation CPU service in microseconds, independent of wall-clock uptime.
AM_DEVREG(36, TIMER_CPUTIME, RD, uint64_t us);

// Station address in Ethernet wire order. NET_CONFIG remains a presence probe.
AM_DEVREG(37, NET_MAC, RD, uint8_t addr[6]);
#endif

// Input

#define AM_KEYS(_) \
    _(ESCAPE) \
    _(F1) \
    _(F2) \
    _(F3) \
    _(F4) \
    _(F5) \
    _(F6) \
    _(F7) \
    _(F8) \
    _(F9) \
    _(F10) \
    _(F11) \
    _(F12) \
    _(GRAVE) \
    _(1) \
    _(2) \
    _(3) \
    _(4) \
    _(5) \
    _(6) \
    _(7) \
    _(8) \
    _(9) \
    _(0) \
    _(MINUS) \
    _(EQUALS) \
    _(BACKSPACE) \
    _(TAB) \
    _(Q) \
    _(W) \
    _(E) \
    _(R) \
    _(T) \
    _(Y) \
    _(U) \
    _(I) \
    _(O) \
    _(P) \
    _(LEFTBRACKET) \
    _(RIGHTBRACKET) \
    _(BACKSLASH) \
    _(CAPSLOCK) \
    _(A) \
    _(S) \
    _(D) \
    _(F) \
    _(G) \
    _(H) \
    _(J) \
    _(K) \
    _(L) \
    _(SEMICOLON) \
    _(APOSTROPHE) \
    _(RETURN) \
    _(LSHIFT) \
    _(Z) \
    _(X) \
    _(C) \
    _(V) \
    _(B) \
    _(N) \
    _(M) \
    _(COMMA) \
    _(PERIOD) \
    _(SLASH) \
    _(RSHIFT) \
    _(LCTRL) \
    _(APPLICATION) \
    _(LALT) \
    _(SPACE) \
    _(RALT) \
    _(RCTRL) \
    _(UP) \
    _(DOWN) \
    _(LEFT) \
    _(RIGHT) \
    _(INSERT) \
    _(DELETE) \
    _(HOME) \
    _(END) \
    _(PAGEUP) \
    _(PAGEDOWN)

#define AM_KEY_NAMES(key) AM_KEY_##key,

enum
{
    AM_KEY_NONE = 0,
    AM_KEYS(AM_KEY_NAMES)
};

// GPU

#define AM_GPU_TEXTURE 1
#define AM_GPU_SUBTREE 2
#define AM_GPU_NULL 0xffffffff

typedef uint32_t gpuptr_t;

struct gpu_texturedesc
{
    uint16_t w, h;
    gpuptr_t pixels;
} __attribute__((packed));

struct gpu_canvas
{
    uint16_t type, w, h, x1, y1, w1, h1;
    gpuptr_t sibling;

    union
    {
        gpuptr_t child;
        struct gpu_texturedesc texture;
    };
} __attribute__((packed));
