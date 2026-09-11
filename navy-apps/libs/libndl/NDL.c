#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <time.h>
#include <fcntl.h>
#include <assert.h>
#include <errno.h>

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC ((clockid_t)4)
int clock_gettime(clockid_t clock_id, struct timespec *tp);
#endif

static int screen_w = 0, screen_h = 0;
static int canvas_w = 0, canvas_h = 0;
static int canvas_x = 0, canvas_y = 0;

// For keyboard.
static int eventsFd = -1;

// For framebuffer.
static int fbFd = -1;

/* Managed clients share pixels with NWM; standalone clients use /dev/fb. */
static uint32_t *managed_canvas;
static size_t managed_canvas_bytes;

/*
 * NWM sends newline-delimited records over a byte stream. A pipe read can end
 * inside a record or contain several records, so the handshake and event path
 * must share their unread bytes. Standalone device reads keep their own ABI.
 */
enum { NWM_INPUT_CAPACITY = 256 };
static char nwm_input[NWM_INPUT_CAPACITY];
static size_t nwm_input_used;
static int nwm_discarding_record;

static int nwm_read_record(char *buffer, int capacity)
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
                if (record_bytes > (size_t)capacity)
                {
                    /* A later call with more room can still receive this record. */
                    errno = EMSGSIZE;
                    return -1;
                }

                memcpy(buffer, nwm_input, record_bytes);

                if (record_bytes < (size_t)capacity)
                    buffer[record_bytes] = '\0';
            }

            memmove(nwm_input, nwm_input + record_bytes, nwm_input_used - record_bytes);
            nwm_input_used -= record_bytes;

            if (!nwm_discarding_record)
                return (int)record_bytes;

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

        const ssize_t count = read(eventsFd, nwm_input + nwm_input_used,
                                   sizeof(nwm_input) - nwm_input_used);

        if (count <= 0)
        {
            /* EAGAIN retains a partial record until more bytes arrive. */
            return (int)count;
        }

        nwm_input_used += (size_t)count;
    }
}

static void clear_full_framebuffer(int width, int height)
{
    assert(fbFd >= 0);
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
    assert(lseek(fbFd, 0, SEEK_SET) == 0);
    assert(write(fbFd, black_frame, frame_bytes) == (ssize_t)frame_bytes);

    free(black_frame);
}

/* initTick holds the millisecond timestamp taken at NDL_Init() */
static uint32_t initTick = 0;

static uint32_t monotonic_ms(void)
{
    struct timespec ts;

    assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull);
}

static int sbFd = -1;
static int sbctlFd = -1;

uint32_t NDL_GetTicks()
{
    // Keep SDL/NDL frame pacing on monotonic uptime, not wall-clock RTC time.
    return monotonic_ms() - initTick;
}

int NDL_PollEvent(char *buf, int len)
{
    /*
     * /dev/events already serialises keyboard and mouse records as short text
     * lines.  NDL leaves the text format intact; miniSDL is the layer that maps
     * names and coordinates to SDL event structures.
     */
    // Open keyborad file.

    if (eventsFd == -1)
    {
        eventsFd = open("/dev/events", O_RDONLY | O_CLOEXEC);
    }

    if (eventsFd < 0)
    {
        assert(0);
        return 0;
    }

    const int readLen = getenv("NWM_APP") != NULL
        ? nwm_read_record(buf, len)
        : (int)read(eventsFd, buf, len);
    return readLen > 0 ? readLen : 0;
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
         * the framebuffer.  Standalone Navy apps skip this path and use /dev/fb.
         */
        int fbctl = 4;
        fbFd = 5;
        eventsFd = 3;
        screen_w = *w;
        screen_h = *h;
        char buf[64];
        int len = sprintf(buf, "%d %d", screen_w, screen_h);
        // let NWM resize the window and create the frame buffer
        assert(write(fbctl, buf, len) == len);

        while (1)
        {
            // 3 = evtdev
            int nread = nwm_read_record(buf, sizeof(buf));

            if (nread == 0)
            {
                /* EOF means the manager has gone away; polling cannot recover. */
                fprintf(stderr, "NWM closed the window event pipe\n");
                exit(1);
            }

            if (nread < 0)
            {
                if (errno != EAGAIN && errno != EINTR)
                {
                    perror("NWM window handshake");
                    exit(1);
                }

                continue;
            }

            /* The parser returns exactly one record, including its newline. */
            buf[nread - 1] = '\0';

            int negotiated_w, negotiated_h;

            if (sscanf(buf, "mmap ok %d %d", &negotiated_w, &negotiated_h) == 2)
            {
                /* Zero-size requests let the manager reserve its decorations. */
                assert(negotiated_w > 0 && negotiated_h > 0);
                screen_w = negotiated_w;
                screen_h = negotiated_h;
                break;
            }

            if (strcmp(buf, "mmap ok") == 0)
                break;
        }

        close(fbctl);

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
        assert(canvas_w > 0 && canvas_h > 0);
        /*
         * A full-frame write would copy every pixel inside the kernel with
         * interrupts masked. Drawing through shared pages keeps that work in
         * user space, where the timer can give the manager its next turn.
         */
        managed_canvas_bytes = (size_t)canvas_w * (size_t)canvas_h * sizeof(uint32_t);
        managed_canvas = mmap(NULL, managed_canvas_bytes, PROT_READ | PROT_WRITE,
                              MAP_SHARED, fbFd, 0);
        assert(managed_canvas != MAP_FAILED);
        memset(managed_canvas, 0, managed_canvas_bytes);
        return;
    }

    const int fd = open("/proc/dispinfo", O_RDONLY | O_CLOEXEC);
    assert(fd >= 0);

    char buffer[64];

    assert(read(fd, buffer, sizeof(buffer)) >= 0);
    assert(close(fd) == 0);

    // Get Screen Size
    assert(sscanf(buffer, "WIDTH:%d\nHEIGHT:%d\n", &screen_w, &screen_h) == 2);

    // Make sure we check if both zero before assign canvas's size....

    if (*w == 0 && *h == 0)
    {
        *w = screen_w;
        *h = screen_h;
    }

    canvas_h = *h;
    canvas_w = *w;

    // Ensure canvas size is smaller or equal to screen size.
    assert(canvas_h <= screen_h && canvas_w <= screen_w);

    // Move canvas x and y to middle.
    canvas_x = (screen_w - canvas_w) / 2;
    canvas_y = (screen_h - canvas_h) / 2;

    // Open file, if failed, just exit.
    fbFd = open("/dev/fb", O_WRONLY | O_CLOEXEC);
    assert(fbFd >= 0);

    clear_full_framebuffer(screen_w, screen_h);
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
    assert(fbFd >= 0);

    if (w <= 0 || h <= 0)
    {
        return;
    }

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
        assert(lseek(fbFd, offset, SEEK_SET) == offset);
        assert(write(fbFd, pixels, bytes) == (ssize_t)bytes);
        return;
    }

    for (int row = 0; row < h; ++row)
    {
        const off_t offset = ((off_t)(canvas_y + y + row) * screen_w + (canvas_x + x)) * sizeof(uint32_t);

        // Located
        assert(lseek(fbFd, offset, SEEK_SET) == offset);

        // Write data.
        const size_t row_bytes = (size_t)w * sizeof(uint32_t);
        assert(write(fbFd, pixels + row * w, row_bytes) == (ssize_t)row_bytes);
    }
}

void NDL_OpenAudio(int freq, int channels, int samples)
{
    if (sbctlFd < 0)
    {
        /*
         * The same descriptor is also used by NDL_QueryAudio().  Open it read/write
         * here so audio clients can configure the stream and then poll writable
         * capacity without reopening the control device.
         */
        sbctlFd = open("/dev/sbctl", O_RDWR | O_CLOEXEC);
        assert(sbctlFd >= 0);
    }

    uint32_t cfg[3];
    cfg[0] = (uint32_t)freq;
    cfg[1] = (uint32_t)channels;
    cfg[2] = (uint32_t)samples;
    /*
     * The sound-control device treats this three-word write as the complete
     * stream configuration.  SDL's sample format is not sent here; callers must
     * ensure the byte stream written to /dev/sb matches the device expectation.
     */
    // Write exactly 12 bytes
    ssize_t w = write(sbctlFd, cfg, sizeof(cfg));
    assert(w == (ssize_t)sizeof(cfg));

    if (sbFd < 0)
    {
        sbFd = open("/dev/sb", O_WRONLY | O_CLOEXEC);
        assert(sbFd >= 0);
    }
}

void NDL_CloseAudio()
{
    if (sbFd >= 0)
    {
        close(sbFd);
        sbFd = -1;
    }

    if (sbctlFd >= 0)
    {
        close(sbctlFd);
        sbctlFd = -1;
    }
}

int NDL_PlayAudio(void *buf, int len)
{
    assert(sbFd >= 0);
    /*
     * /dev/sb write is blocking until all bytes are accepted.  Looping here keeps
     * miniSDL's audio pump simple: once it has queried enough free space, it can
     * treat a short write as progress rather than rebuilding the callback buffer.
     */
    int written = 0;

    while (written < len)
    {
        ssize_t w = write(sbFd, (uint8_t *)buf + written, len - written);

        if (w <= 0)
            return written; // should not happen, but be safe
        written += (int)w;
    }

    return written;
}

int NDL_QueryAudio()
{
    if (sbctlFd < 0)
    {
        // open on demand for read as well
        sbctlFd = open("/dev/sbctl", O_RDWR | O_CLOEXEC);
        assert(sbctlFd >= 0);
    }

    int free_bytes = 0;
    /*
     * The control device returns remaining writable capacity in bytes.  SDL uses
     * that value to avoid overfilling the queue before making a blocking write to
     * /dev/sb.
     */
    ssize_t r = read(sbctlFd, &free_bytes, sizeof(free_bytes));

    if (r < (ssize_t)sizeof(free_bytes))
        return 0;
    return free_bytes;
}

int NDL_Init(uint32_t flags)
{
    (void)flags;
    nwm_input_used = 0;
    nwm_discarding_record = 0;

    if (getenv("NWM_APP"))
    {
        eventsFd = 3;
    }

    // Record the zero point in monotonic milliseconds.
    initTick = monotonic_ms();

    return 0;
}

void NDL_Quit()
{
    nwm_input_used = 0;
    nwm_discarding_record = 0;

    if (managed_canvas != NULL)
    {
        /* Release our mapping before dropping the canvas descriptor. */
        assert(munmap(managed_canvas, managed_canvas_bytes) == 0);
        managed_canvas = NULL;
        managed_canvas_bytes = 0;
    }

    // Close fds.

    if (eventsFd >= 0)
    {
        assert(close(eventsFd) == 0);
        eventsFd = -1;
    }

    if (fbFd >= 0)
    {
        assert(close(fbFd) == 0);
        fbFd = -1;
    }

    if (sbFd >= 0)
    {
        assert(close(sbFd) == 0);
        sbFd = -1;
    }

    if (sbctlFd >= 0)
    {
        assert(close(sbctlFd) == 0);
        sbctlFd = -1;
    }
}
