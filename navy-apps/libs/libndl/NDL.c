#include <NDL.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/audio.h>
#include <sys/framebuffer.h>
#include <limits.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <assert.h>
#include <errno.h>

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC ((clockid_t)4)
int clock_gettime(clockid_t clock_id, struct timespec *tp);
#endif

static int screen_w = 0, screen_h = 0;
static int canvas_w = 0, canvas_h = 0;
static int canvas_x = 0, canvas_y = 0;

static int keyboardFd = -1;
static int mouseFd = -1;
static int nwmEventFd = -1;
static int audioFd = -1;
static int framebufferFd = -1;
static bool prefer_mouse;
static bool nwm_mouse;

/* Managed clients share pixels with NWM; standalone clients use /dev/framebuffer. */
static uint32_t *managed_canvas;
static size_t managed_canvas_bytes;
static volatile uint32_t *managed_cursor;
static uint32_t cursor_shape = FRAMEBUFFER_CURSOR_DEFAULT;

/*
 * NWM sends newline-delimited records over a byte stream. A pipe read can end
 * inside a record or contain several records, so the handshake and event path
 * must share their unread bytes. Standalone device reads keep their own ABI.
 */
enum { NWM_INPUT_CAPACITY = 256 };
static char nwm_input[NWM_INPUT_CAPACITY];
static size_t nwm_input_used;
static int nwm_discarding_record;

enum RecordFilter
{
    ANY_RECORD,
    KEYBOARD_RECORD,
    MOUSE_RECORD
};

static int nwm_read_record(char *buffer, int capacity, enum RecordFilter filter)
{
    if (buffer == NULL || capacity <= 0)
    {
        errno = EINVAL;
        return -1;
    }

    for (;;)
    {
        char *newline = memchr(nwm_input, '\n', nwm_input_used);

        if (newline != NULL)
        {
            const size_t record_bytes = (size_t)(newline - nwm_input) + 1;

            if (!nwm_discarding_record)
            {
                /* Dedicated polls leave other records at the head of the
                 * shared stream. The combined poll preserves their order. */
                if (filter == KEYBOARD_RECORD &&
                    (record_bytes < 3 || (memcmp(nwm_input, "kd ", 3) != 0 && memcmp(nwm_input, "ku ", 3) != 0)))
                {
                    return 0;
                }

                if (filter == MOUSE_RECORD &&
                    (record_bytes < 3 || nwm_input[0] != 'm' || !strchr("mdwu", nwm_input[1]) || nwm_input[2] != ' '))
                {
                    return 0;
                }

                if (record_bytes > (size_t)capacity)
                {
                    /* A later call with more room can still receive this record. */
                    errno = EMSGSIZE;
                    return -1;
                }

                memcpy(buffer, nwm_input, record_bytes);

                if (record_bytes < (size_t)capacity)
                {
                    buffer[record_bytes] = '\0';
                }
            }

            memmove(nwm_input, nwm_input + record_bytes, nwm_input_used - record_bytes);
            nwm_input_used -= record_bytes;

            if (!nwm_discarding_record)
            {
                return (int)record_bytes;
            }

            /* Discard an oversized record through its delimiter, never its tail
             * as a separate event. Any following record remains in the buffer.
             */
            nwm_discarding_record = 0;
            continue;
        }

        if (nwm_input_used == sizeof(nwm_input))
        {
            nwm_input_used = 0;
            nwm_discarding_record = 1;
            errno = EMSGSIZE;
            return -1;
        }

        const ssize_t count = read(nwmEventFd, nwm_input + nwm_input_used,
                                   sizeof(nwm_input) - nwm_input_used);

        if (count <= 0)
        {
            /* EAGAIN retains a partial record until more bytes arrive. */
            return (int)count;
        }

        nwm_input_used += (size_t)count;
    }
}

static void write_framebuffer(off_t offset, const uint32_t *pixels, size_t bytes)
{
    if (lseek(framebufferFd, offset, SEEK_SET) != offset)
    {
        perror("seek /dev/framebuffer");
        abort();
    }

    const ssize_t written = write(framebufferFd, pixels, bytes);
    if (written != (ssize_t)bytes)
    {
        if (written >= 0)
            errno = EIO;
        perror("write /dev/framebuffer");
        abort();
    }
}

static void clear_full_framebuffer(int width, int height)
{
    assert(framebufferFd >= 0);
    assert(width > 0 && height > 0);

    const size_t frame_bytes = (size_t)width * (size_t)height * sizeof(uint32_t);
    uint32_t *black_frame = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
    assert(black_frame != NULL);

    /*
     * NDL centers an app canvas inside the physical display. If a new app opens
     * a smaller canvas, its later NDL_DrawRect() calls only repaint that centered
     * rectangle; pixels outside the canvas keep the previous app's framebuffer
     * contents. Clear the whole physical framebuffer once at canvas-open time so
     * transitions such as NTerm -> PAL do not leave NTerm's white background
     * around PAL's smaller game image.
     */
    write_framebuffer(0, black_frame, frame_bytes);

    free(black_frame);
}

/* initTick holds the millisecond timestamp taken at NDL_Init() */
static uint32_t initTick = 0;

static uint32_t monotonic_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
    {
        perror("clock_gettime(CLOCK_MONOTONIC)");
        abort();
    }

    return (uint32_t)((uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull);
}

uint32_t NDL_GetTicks()
{
    // Keep SDL/NDL frame pacing on monotonic uptime, not wall-clock RTC time.
    return monotonic_ms() - initTick;
}

static int open_input(int *fd, const char *path)
{
    if (*fd < 0)
        *fd = open(path, O_RDONLY | O_CLOEXEC);

    return *fd;
}

static int poll_device(int *fd, const char *path, char *buf, int len)
{
    if (!buf || len <= 0)
        return 0;

    if (open_input(fd, path) < 0)
    {
        perror(path);
        exit(1);
    }

    const ssize_t count = read(*fd, buf, len);
    return count > 0 ? (int)count : 0;
}

int NDL_PollKeyboard(char *buf, int len)
{
    if (nwmEventFd >= 0)
    {
        const int count = nwm_read_record(buf, len, KEYBOARD_RECORD);
        return count > 0 ? count : 0;
    }

    return poll_device(&keyboardFd, "/dev/keyboard", buf, len);
}

int NDL_PollMouse(char *buf, int len)
{
    if (nwmEventFd >= 0)
    {
        const int count = nwm_mouse ? nwm_read_record(buf, len, MOUSE_RECORD) : 0;
        return count > 0 ? count : 0;
    }

    return poll_device(&mouseFd, "/dev/mouse", buf, len);
}

int NDL_PollEvent(char *buf, int len)
{
    if (!buf || len <= 0)
    {
        return 0;
    }

    if (nwmEventFd >= 0)
    {
        const int count = nwm_read_record(buf, len, ANY_RECORD);
        return count > 0 ? count : 0;
    }

    /* Both reads consume input. Alternate the first choice to keep hotkeys
     * responsive during mouse movement without discarding a second record. */
    const bool mouse_first = prefer_mouse;
    prefer_mouse = !prefer_mouse;

    const int count = mouse_first ? NDL_PollMouse(buf, len) : NDL_PollKeyboard(buf, len);

    if (count > 0)
    {
        return count;
    }

    return mouse_first ? NDL_PollKeyboard(buf, len) : NDL_PollMouse(buf, len);
}

int NDL_WaitInput(int timeout_ms, int wake_fd)
{
    struct pollfd fds[3];
    nfds_t count = 0;

    if (nwmEventFd >= 0)
    {
        /* A pipe read can contain several records. A complete buffered
         * record remains readable even if the kernel pipe is now empty. */
        if (memchr(nwm_input, '\n', nwm_input_used))
            return 1;

        fds[count++] = (struct pollfd){.fd = nwmEventFd, .events = POLLIN};
    }
    else
    {
        if (open_input(&keyboardFd, "/dev/keyboard") < 0 || open_input(&mouseFd, "/dev/mouse") < 0)
            return -1;

        fds[count++] = (struct pollfd){.fd = keyboardFd, .events = POLLIN};
        fds[count++] = (struct pollfd){.fd = mouseFd, .events = POLLIN};
    }

    if (wake_fd >= 0)
        fds[count++] = (struct pollfd){.fd = wake_fd, .events = POLLIN};

    const int result = poll(fds, count, timeout_ms);
    if (result <= 0)
        return result;

    short events = 0;
    for (nfds_t i = 0; i < count; ++i)
        events |= fds[i].revents;

    /* Drain any records delivered alongside POLLHUP before EOF. */
    if (events & POLLIN)
        return 1;

    errno = events & POLLNVAL ? EBADF : events & POLLHUP ? EPIPE : EIO;
    return -1;
}

int NDL_GetDisplaySize(int *w, int *h)
{
    if (w == NULL || h == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    unsigned long width, height;

    if (getenv("NWM_APP"))
    {
        /* The manager owns the physical device. Its display limits are
         * available even before the client has negotiated fd 5. */
        const char *size = getenv("NWM_DISPLAY_SIZE");
        char *end;
        if (!size || *size < '0' || *size > '9')
        {
            errno = EINVAL;
            return -1;
        }

        width = strtoul(size, &end, 10);
        if (*end != 'x' || end[1] < '0' || end[1] > '9')
        {
            errno = EINVAL;
            return -1;
        }

        height = strtoul(end + 1, &end, 10);
        if (*end != '\0')
        {
            errno = EINVAL;
            return -1;
        }
    }
    else
    {
        if (framebufferFd < 0)
        {
            framebufferFd = open("/dev/framebuffer", O_WRONLY | O_CLOEXEC);
            if (framebufferFd < 0)
                return -1;
        }

        FramebufferInfo info;
        if (ioctl(framebufferFd, FRAMEBUFFER_GET_INFO, &info) < 0)
            return -1;

        width = info.width;
        height = info.height;
    }

    /* Byte offsets must fit even on the 32-bit guest targets. */
    if (width == 0 || height == 0 || width > INT_MAX / sizeof(uint32_t) / height)
    {
        errno = EINVAL;
        return -1;
    }

    *w = (int)width;
    *h = (int)height;
    return 0;
}

void NDL_OpenCanvas(int *w, int *h)
{
    // Ensure not NULL.
    assert(w && h);

    if (getenv("NWM_APP"))
    {
        /*
         * Under NWM, file descriptors 3/4/5 are part of the window-manager ABI:
         * fd 4 requests the window size, fd 3 reports mmap readiness, and fd 5 is
         * the framebuffer.  Standalone Navy apps skip this path and use /dev/framebuffer.
         */
        int controlFd = 4;
        framebufferFd = 5;
        nwmEventFd = 3;
        screen_w = *w;
        screen_h = *h;

        char buf[64];
        bool cursor = false;
        int len = snprintf(buf, sizeof(buf), "%d %d%s", screen_w, screen_h, nwm_mouse ? " mouse cursor" : "");

        // let NWM resize the window and create the frame buffer
        if (write(controlFd, buf, len) != len)
        {
            fprintf(stderr, "NWM canvas request failed\n");
            exit(1);
        }

        while (1)
        {
            // 3 = evtdev
            int nread = nwm_read_record(buf, sizeof(buf), ANY_RECORD);

            if (nread == 0)
            {
                /* EOF means the manager has gone away; polling cannot recover. */
                fprintf(stderr, "NWM closed the window event pipe\n");
                exit(1);
            }

            if (nread < 0)
            {
                if (errno == EAGAIN && NDL_WaitInput(-1, -1) >= 0)
                    continue;

                if (errno != EINTR)
                {
                    perror("NWM window handshake");
                    exit(1);
                }

                continue;
            }

            /* The parser returns exactly one record, including its newline. */
            buf[nread - 1] = '\0';

            int negotiated_w, negotiated_h;
            char feature[8] = {};
            int fields = sscanf(buf, "mmap ok %d %d %7s", &negotiated_w, &negotiated_h, feature);

            if (fields >= 2)
            {
                /* Older managers accept the mouse request but map pixels only. */
                cursor = nwm_mouse && fields == 3 && !strcmp(feature, "cursor");
                screen_w = negotiated_w;
                screen_h = negotiated_h;
                break;
            }

            if (strcmp(buf, "mmap ok") == 0)
            {
                break;
            }
        }

        close(controlFd);

        if (screen_w <= 0 || screen_h <= 0 || (size_t)screen_w > (INT_MAX / sizeof(uint32_t) - cursor) / (size_t)screen_h)
        {
            fprintf(stderr, "NWM returned an invalid canvas size\n");
            exit(1);
        }

        /*
         * A managed canvas is exactly the requested client area.  Its pixels
         * belong to fd 5 and its events to fd 3; opening physical devices here
         * would bypass the manager and overwrite another application's display.
         */
        canvas_w = screen_w;
        canvas_h = screen_h;
        *w = canvas_w;
        *h = canvas_h;
        canvas_x = canvas_y = 0;

        /*
         * A full-frame write would copy every pixel inside the kernel with
         * interrupts masked. Drawing through shared pages keeps that work in
         * user space, where the timer can give the manager its next turn.
         */
        size_t pixels = (size_t)canvas_w * (size_t)canvas_h;
        managed_canvas_bytes = (pixels + cursor) * sizeof(uint32_t);
        managed_canvas = mmap(NULL, managed_canvas_bytes, PROT_READ | PROT_WRITE,
                              MAP_SHARED, framebufferFd, 0);

        if (managed_canvas == MAP_FAILED && cursor)
        {
            /* A page-aligned canvas may need one more page for the optional slot. */
            cursor = false;
            managed_canvas_bytes = pixels * sizeof(uint32_t);
            managed_canvas = mmap(NULL, managed_canvas_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, framebufferFd, 0);
        }

        if (managed_canvas == MAP_FAILED)
        {
            perror("NWM canvas mapping");
            exit(1);
        }

        memset(managed_canvas, 0, managed_canvas_bytes);
        managed_cursor = cursor ? managed_canvas + pixels : NULL;
        return;
    }

    if (NDL_GetDisplaySize(&screen_w, &screen_h) < 0)
    {
        perror("NDL_OpenCanvas: display size");
        exit(1);
    }

    if (*w == 0 && *h == 0)
    {
        *w = screen_w;
        *h = screen_h;
    }

    canvas_h = *h;
    canvas_w = *w;

    // Ensure canvas size is smaller or equal to screen size.
    assert(canvas_w > 0 && canvas_h > 0 && canvas_h <= screen_h && canvas_w <= screen_w);

    // Move canvas x and y to middle.
    canvas_x = (screen_w - canvas_w) / 2;
    canvas_y = (screen_h - canvas_h) / 2;

    clear_full_framebuffer(screen_w, screen_h);
}

int NDL_SetCursor(uint32_t shape)
{
    if (shape >= FRAMEBUFFER_CURSOR_COUNT)
    {
        errno = EINVAL;
        return -1;
    }

    if (!canvas_w || !canvas_h)
    {
        errno = ENODEV;
        return -1;
    }

    if (managed_canvas && !managed_cursor)
    {
        errno = ENOTTY;
        return -1;
    }

    if (shape == cursor_shape)
    {
        return 0;
    }

    if (managed_cursor)
    {
        *managed_cursor = shape;
    }
    else if (ioctl(framebufferFd, FRAMEBUFFER_SET_CURSOR, &shape) < 0)
    {
        return -1;
    }

    cursor_shape = shape;
    return 0;
}

void NDL_TranslateMouse(int *x, int *y)
{
    /*
     * Mouse devices report physical framebuffer positions, but apps draw inside
     * the centred canvas. Convert to canvas-local coordinates and keep edge
     * input inside the drawable area once a canvas size is known.  This is the
     * second half of mouse coordinate normalisation: NEMU first maps resized host
     * window positions back to framebuffer space, then NDL maps framebuffer space
     * to the app canvas.
     */

    if (x != NULL)
    {
        *x -= canvas_x;

        if (canvas_w > 0)
        {
            if (*x < 0)
                *x = 0;

            if (*x >= canvas_w)
                *x = canvas_w - 1;
        }
    }

    if (y != NULL)
    {
        *y -= canvas_y;

        if (canvas_h > 0)
        {
            if (*y < 0)
                *y = 0;

            if (*y >= canvas_h)
                *y = canvas_h - 1;
        }
    }
}

void NDL_DrawRect(uint32_t *pixels, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
    {
        return;
    }

    /* A display-size query can open the device before a video mode is
     * accepted. A software surface has no destination until a canvas exists. */
    if (canvas_w == 0 || canvas_h == 0)
    {
        errno = ENODEV;
        return;
    }

    assert(framebufferFd >= 0);

    if (managed_canvas != NULL)
    {
        /* Validate before pointer arithmetic; subtraction avoids signed overflow. */
        assert(x >= 0 && y >= 0 && x < canvas_w && y < canvas_h);
        assert(w <= canvas_w - x && h <= canvas_h - y);

        if (x == 0 && w == canvas_w)
        {
            memcpy(managed_canvas + (size_t)y * canvas_w, pixels,
                   (size_t)w * (size_t)h * sizeof(uint32_t));
            return;
        }

        /* Source rows are packed; destination rows retain the canvas stride. */
        for (int row = 0; row < h; row++)
        {
            uint32_t *destination = managed_canvas + (size_t)(y + row) * canvas_w + x;
            memcpy(destination, pixels + (size_t)row * w, (size_t)w * sizeof(uint32_t));
        }

        return;
    }

    /*
     * If the rectangle covers whole physical framebuffer rows, one contiguous
     * write is enough.  This is the common full-screen image path for ONScripter
     * on a 400x300 canvas, and it avoids one syscall and one VGA sync per row.
     */

    if (canvas_x + x == 0 && w == screen_w)
    {
        const off_t offset = (off_t)(canvas_y + y) * screen_w * (off_t)sizeof(uint32_t);
        const size_t bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
        write_framebuffer(offset, pixels, bytes);
        return;
    }

    for (int row = 0; row < h; ++row)
    {
        const off_t offset = ((off_t)(canvas_y + y + row) * screen_w + (canvas_x + x)) * sizeof(uint32_t);

        write_framebuffer(offset, pixels + (size_t)row * w, (size_t)w * sizeof(uint32_t));
    }
}

static int open_audio(void)
{
    /* A capacity query can precede the first configuration. */
    if (audioFd < 0)
    {
        audioFd = open("/dev/audio", O_RDWR | O_CLOEXEC);
        if (audioFd < 0)
        {
            perror("open /dev/audio");
            abort();
        }
    }

    return audioFd;
}

void NDL_OpenAudio(int freq, int channels, int samples)
{
    AudioConfig config = {.freq = freq, .channels = channels, .samples = samples};
    if (ioctl(open_audio(), AUDIO_SET_CONFIG, &config) < 0)
    {
        perror("AUDIO_SET_CONFIG");
        abort();
    }
}

void NDL_CloseAudio()
{
    if (audioFd >= 0)
    {
        if (close(audioFd) < 0)
            perror("close /dev/audio");
        audioFd = -1;
    }
}

int NDL_PlayAudio(void *buf, int len)
{
    assert(audioFd >= 0);
    int written = 0;

    while (written < len)
    {
        ssize_t w = write(audioFd, (uint8_t *)buf + written, len - written);

        if (w <= 0)
            return written;

        written += (int)w;
    }

    return written;
}

int NDL_QueryAudio()
{
    int32_t free_bytes;
    ssize_t count = read(open_audio(), &free_bytes, sizeof(free_bytes));
    return count == sizeof(free_bytes) ? free_bytes : 0;
}

int NDL_Init(uint32_t flags)
{
    nwm_mouse = (flags & NDL_INIT_NWM_MOUSE) != 0;
    prefer_mouse = false;
    nwm_input_used = 0;
    nwm_discarding_record = 0;

    if (getenv("NWM_APP"))
    {
        nwmEventFd = 3;
    }

    // Record the zero point in monotonic milliseconds.
    initTick = monotonic_ms();

    return 0;
}

static void close_device(int *fd)
{
    if (*fd >= 0)
    {
        if (close(*fd) < 0)
            perror("NDL device close");
        *fd = -1;
    }
}

void NDL_Quit()
{
    if (cursor_shape != FRAMEBUFFER_CURSOR_DEFAULT && NDL_SetCursor(FRAMEBUFFER_CURSOR_DEFAULT) < 0)
    {
        perror("restore framebuffer cursor");
    }

    cursor_shape = FRAMEBUFFER_CURSOR_DEFAULT;
    managed_cursor = NULL;
    nwm_mouse = false;
    nwm_input_used = 0;
    nwm_discarding_record = 0;

    if (managed_canvas != NULL)
    {
        /* Release our mapping before dropping the canvas descriptor. */
        if (munmap(managed_canvas, managed_canvas_bytes) < 0)
        {
            perror("NDL canvas unmap");
        }

        managed_canvas = NULL;
        managed_canvas_bytes = 0;
    }

    close_device(&keyboardFd);
    close_device(&mouseFd);
    close_device(&nwmEventFd);
    close_device(&framebufferFd);
    screen_w = screen_h = 0;
    canvas_w = canvas_h = 0;
    canvas_x = canvas_y = 0;

    NDL_CloseAudio();
}
