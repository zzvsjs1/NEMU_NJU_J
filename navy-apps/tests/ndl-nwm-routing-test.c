#define _GNU_SOURCE

#include <assert.h>
#include <fcntl.h>
#include <errno.h>
/* glibc marks the poll buffer write-only. Our stub also checks its inputs. */
#define poll host_poll
#include <poll.h>
#undef poll
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/framebuffer.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <NDL.h>

static uint32_t canvas[13];
static unsigned canvas_map_calls, canvas_unmap_calls;
static int canvas_mapped;

/* NULL chunks model EAGAIN between fragments; reads never add a terminator. */
static const char *input_chunks[16];
static size_t input_count, input_index, input_offset;
static unsigned read_calls, wait_calls;
static short poll_events = POLLIN;

int poll(struct pollfd *fds, nfds_t count, int timeout)
{
    /* Every simulated EAGAIN in the handshake must sleep on fd 3. */
    assert(count == 1 && fds[0].fd == 3 && fds[0].events == POLLIN && timeout == -1);
    ++wait_calls;
    fds[0].revents = poll_events;
    return 1;
}

static void set_input(const char *const chunks[], size_t count)
{
    assert(count <= sizeof(input_chunks) / sizeof(input_chunks[0]));
    memcpy(input_chunks, chunks, count * sizeof(*chunks));
    input_count = count;
    input_index = input_offset = read_calls = 0;
}

static int negotiate_size;
static int request_mouse;
static int cursor_reply;
static int standalone;
static unsigned cursor_calls;
static uint32_t host_cursor;
static int control_closed;
static int framebuffer_closed;
static int events_closed;

int clock_gettime(clockid_t clock_id, struct timespec *result)
{
    assert(clock_id == CLOCK_MONOTONIC);
    result->tv_sec = 1;
    result->tv_nsec = 0;
    return 0;
}

int open(const char *path, int flags, ...)
{
    if (standalone && !strcmp(path, "/dev/keyboard"))
    {
        errno = EMFILE;
        return -1;
    }

    /* Managed clients must never reopen the physical event or framebuffer device. */
    assert(standalone && !strcmp(path, "/dev/framebuffer") && (flags & O_ACCMODE) == O_WRONLY);
    return 6;
}

int ioctl(int fd, unsigned long request, ...)
{
    assert(standalone && fd == 6);
    va_list args;
    va_start(args, request);

    if (request == FRAMEBUFFER_GET_INFO)
    {
        FramebufferInfo *info = va_arg(args, FramebufferInfo *);
        *info = (FramebufferInfo){.width = 4, .height = 3};
        va_end(args);
        return 0;
    }

    assert(request == FRAMEBUFFER_SET_CURSOR);
    uint32_t shape = *va_arg(args, uint32_t *);
    va_end(args);

    if (++cursor_calls == 1)
    {
        errno = EIO;
        return -1;
    }

    host_cursor = shape;
    return 0;
}

ssize_t read(int fd, void *buffer, size_t length)
{
    assert(fd == 3);
    assert(++read_calls < 100 && "Client stalled while parsing an input stream");

    if (input_index == input_count || input_chunks[input_index] == NULL)
    {
        if (input_index < input_count)
            input_index++;

        errno = EAGAIN;
        return -1;
    }

    const char *chunk = input_chunks[input_index];
    size_t count = strlen(chunk) - input_offset;

    if (count > length)
        count = length;

    memcpy(buffer, chunk + input_offset, count);
    input_offset += count;

    if (chunk[input_offset] == '\0')
    {
        input_index++;
        input_offset = 0;
    }

    return (ssize_t)count;
}

ssize_t write(int fd, const void *buffer, size_t length)
{
    if (standalone)
    {
        assert(fd == 6 && length == 48);
        return (ssize_t)length;
    }

    if (fd == 4)
    {
        const char *request = negotiate_size ? "0 0" : "4 3";

        if (request_mouse)
        {
            request = negotiate_size ? "0 0 mouse cursor" : "4 3 mouse cursor";
        }

        assert(length == strlen(request) && memcmp(buffer, request, length) == 0);

        const char *explicit_reply[] = {"mmap ok\nkd A\nku A\n"};
        const char *negotiated_reply[] = {"mm", NULL, "ap ok 4", " 3\nkd A\nku A\n"};

        if (cursor_reply)
        {
            const char *reply[] = {"mmap ok 4 3 cur", NULL, "sor\nkd A\nku A\n"};
            set_input(reply, sizeof(reply) / sizeof(*reply));
        }
        else if (negotiate_size)
        {
            set_input(negotiated_reply, sizeof(negotiated_reply) / sizeof(*negotiated_reply));
        }
        else
        {
            set_input(explicit_reply, sizeof(explicit_reply) / sizeof(*explicit_reply));
        }

        return (ssize_t)length;
    }

    /* A managed redraw must remain in user space so its process is pre-emptible. */
    assert(0 && "Managed canvas pixels must use the shared mapping, not write");
    return -1;
}

off_t lseek(int fd, off_t offset, int whence)
{
    assert(standalone && fd == 6 && offset == 0 && whence == SEEK_SET);
    return 0;
}

void *mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset)
{
    assert(address == NULL && length == (cursor_reply ? 52 : 48));
    assert(protection == (PROT_READ | PROT_WRITE) && flags == MAP_SHARED);
    assert(fd == 5 && offset == 0);
    assert(canvas_map_calls == 0 && !canvas_mapped);

    canvas_map_calls++;
    canvas_mapped = 1;
    return canvas;
}

int munmap(void *address, size_t length)
{
    assert(address == canvas && length == (cursor_reply ? 52 : 48));
    assert(canvas_map_calls == 1 && canvas_unmap_calls == 0 && canvas_mapped);

    canvas_unmap_calls++;
    canvas_mapped = 0;
    return 0;
}

int close(int fd)
{
    if (standalone)
    {
        assert(fd == 6 && host_cursor == FRAMEBUFFER_CURSOR_DEFAULT);
    }
    else if (fd == 3)
    {
        events_closed++;
    }
    else if (fd == 4)
    {
        control_closed++;
    }
    else if (fd == 5)
    {
        /* Release the mapping before giving up the canvas descriptor. */
        assert(!canvas_mapped && canvas_unmap_calls == 1);
        framebuffer_closed++;
    }
    else
    {
        assert(0);
    }

    return 0;
}

static void expect_event(const char *expected)
{
    char event[32] = {0};
    int count = NDL_PollEvent(event, sizeof(event));
    assert(count == (int)strlen(expected));
    assert(memcmp(event, expected, (size_t)count) == 0);
}

static void check_event_stream(void)
{
    assert(NDL_Init(0) == 0);
    char event[32];
    const char *coalesced[] = {"kd A\nku A\nnwm smoke ok\n"};
    set_input(coalesced, 1);
    assert(NDL_PollMouse(event, sizeof(event)) == 0 && read_calls == 0);
    assert(NDL_PollKeyboard(event, sizeof(event)) == 5 && memcmp(event, "kd A\n", 5) == 0);
    assert(NDL_WaitInput(-1, -1) == 1 && wait_calls == 0);
    expect_event("ku A\n");
    assert(NDL_PollKeyboard(event, sizeof(event)) == 0);
    expect_event("nwm smoke ok\n");

    /* Drain a last complete record before signalling a closed manager.
     * Invalid descriptors and I/O errors need different diagnostics. */
    poll_events = POLLIN | POLLHUP;
    assert(NDL_WaitInput(-1, -1) == 1);
    poll_events = POLLHUP;
    assert(NDL_WaitInput(-1, -1) == -1 && errno == EPIPE);
    poll_events = POLLNVAL;
    assert(NDL_WaitInput(-1, -1) == -1 && errno == EBADF);
    poll_events = POLLERR;
    assert(NDL_WaitInput(-1, -1) == -1 && errno == EIO);
    poll_events = POLLIN;

    /* A short caller buffer must leave the complete record available to retry. */
    const char *fragmented[] = {"kd ", NULL, "B\nku", NULL, " B\n"};
    set_input(fragmented, sizeof(fragmented) / sizeof(*fragmented));
    assert(NDL_PollEvent(event, sizeof(event)) == 0);
    assert(NDL_PollEvent(event, 3) == 0);
    expect_event("kd B\n");
    assert(NDL_PollEvent(event, sizeof(event)) == 0);
    expect_event("ku B\n");

    /* Oversized input is discarded through its newline without poisoning the
     * next valid event or growing the parser's fixed storage.
     */
    char oversized[271];
    memset(oversized, 'x', sizeof(oversized) - 2);
    oversized[sizeof(oversized) - 2] = '\n';
    oversized[sizeof(oversized) - 1] = '\0';
    const char *oversized_input[] = {oversized, "kd D\n"};
    set_input(oversized_input, 2);
    assert(NDL_PollEvent(event, sizeof(event)) == 0);
    expect_event("kd D\n");

    /* Init/Quit must not leak buffered input into the next NDL session. */
    const char *old_session[] = {"kd C\nku C\n"};
    set_input(old_session, 1);
    expect_event("kd C\n");
    NDL_Quit();
}

static void check_canvas(int request_default_size, int mouse, int cursor)
{
    negotiate_size = request_default_size;
    request_mouse = mouse;
    cursor_reply = cursor;
    control_closed = framebuffer_closed = events_closed = 0;
    canvas_map_calls = canvas_unmap_calls = 0;
    assert(!canvas_mapped);

    memset(canvas, 0xff, sizeof(canvas));
    assert(NDL_Init(mouse ? NDL_INIT_NWM_MOUSE : 0) == 0);

    int width = request_default_size ? 0 : 4;
    int height = request_default_size ? 0 : 3;
    wait_calls = 0;
    NDL_OpenCanvas(&width, &height);
    assert(wait_calls == (request_default_size || cursor ? 1u : 0u));
    assert(width == 4 && height == 3 && control_closed == 1);
    assert(canvas_map_calls == 1 && canvas_mapped);

    /* Clearing must overwrite the mapped pages, which begin with nonzero data. */
    for (size_t i = 0; i < 12; i++)
    {
        assert(canvas[i] == 0);
    }

    assert(canvas[12] == (cursor ? 0u : UINT32_MAX));

    if (cursor)
    {
        assert(NDL_SetCursor(FRAMEBUFFER_CURSOR_GRAB) == 0);
        assert(canvas[12] == FRAMEBUFFER_CURSOR_GRAB);
        assert(NDL_SetCursor(FRAMEBUFFER_CURSOR_COUNT) == -1 && errno == EINVAL);
    }
    else
    {
        assert(NDL_SetCursor(FRAMEBUFFER_CURSOR_HAND) == -1 && errno == ENOTTY);
    }

    /* A narrow rectangle has packed source rows but a wider destination stride. */
    uint32_t pixels[] = {1, 2, 3, 4};
    NDL_DrawRect(pixels, 1, 1, 2, 2);
    const uint32_t partial_expected[] = {0, 0, 0, 0, 0, 1, 2, 0, 0, 3, 4, 0};
    assert(memcmp(canvas, partial_expected, sizeof(partial_expected)) == 0);

    uint32_t full_frame[12];

    for (size_t i = 0; i < sizeof(full_frame) / sizeof(full_frame[0]); i++)
    {
        full_frame[i] = 0x00112200 + (uint32_t)i;
    }

    NDL_DrawRect(full_frame, 0, 0, 4, 3);
    assert(memcmp(canvas, full_frame, sizeof(full_frame)) == 0);

    /* Full-width rows still honour a nonzero starting row in the mapping. */
    uint32_t row[] = {0x00abcdef, 0x00123456, 0x00765432, 0x00fedcba};
    NDL_DrawRect(row, 0, 1, 4, 1);
    memcpy(full_frame + 4, row, sizeof(row));
    assert(memcmp(canvas, full_frame, sizeof(full_frame)) == 0);
    assert(canvas[12] == (cursor ? FRAMEBUFFER_CURSOR_GRAB : UINT32_MAX));

    expect_event("kd A\n");
    expect_event("ku A\n");

    if (mouse)
    {
        char event[32];
        const char *input[] = {"md LEFT 1", " 2 1\nkd B\nmu LEFT 1 2 0\nmw 0 1 3 0 0\n"};
        set_input(input, 2);

        assert(!NDL_PollKeyboard(event, sizeof(event)));
        assert(NDL_PollMouse(event, sizeof(event)) > 0 && !strcmp(event, "md LEFT 1 2 1\n"));
        assert(!NDL_PollMouse(event, sizeof(event)));

        expect_event("kd B\n");
        expect_event("mu LEFT 1 2 0\n");
        expect_event("mw 0 1 3 0 0\n");
    }

    NDL_Quit();
    assert(canvas_unmap_calls == 1 && !canvas_mapped);
    assert(events_closed == 1 && framebuffer_closed == 1);
}

static void check_standalone_cursor(void)
{
    standalone = 1;
    assert(unsetenv("NWM_APP") == 0);
    assert(NDL_Init(0) == 0);
    assert(NDL_SetCursor(FRAMEBUFFER_CURSOR_ARROW) == -1 && errno == ENODEV);
    assert(NDL_WaitInput(0, -1) == -1 && errno == EMFILE);

    int width = 0, height = 0;
    NDL_OpenCanvas(&width, &height);
    assert(NDL_SetCursor(FRAMEBUFFER_CURSOR_COUNT) == -1 && errno == EINVAL && cursor_calls == 0);
    assert(NDL_SetCursor(FRAMEBUFFER_CURSOR_HAND) == -1 && errno == EIO);
    assert(NDL_SetCursor(FRAMEBUFFER_CURSOR_HAND) == 0 && host_cursor == FRAMEBUFFER_CURSOR_HAND);
    assert(NDL_SetCursor(FRAMEBUFFER_CURSOR_HAND) == 0 && cursor_calls == 2);
    NDL_Quit();
    assert(cursor_calls == 3 && host_cursor == FRAMEBUFFER_CURSOR_DEFAULT);
}

int main(void)
{
    assert(setenv("NWM_APP", "1", 1) == 0);
    int width = 0, height = 0;
    assert(unsetenv("NWM_DISPLAY_SIZE") == 0);
    assert(NDL_GetDisplaySize(&width, &height) == -1 && errno == EINVAL);
    assert(setenv("NWM_DISPLAY_SIZE", "400x300oops", 1) == 0);
    assert(NDL_GetDisplaySize(&width, &height) == -1 && errno == EINVAL);
    assert(width == 0 && height == 0);
    assert(setenv("NWM_DISPLAY_SIZE", "400x300", 1) == 0);
    assert(NDL_GetDisplaySize(&width, &height) == 0 && width == 400 && height == 300);

    check_event_stream();
    check_canvas(0, 0, 0);
    check_canvas(1, 1, 1);
    check_canvas(0, 1, 1);
    check_canvas(1, 1, 0); /* The previous manager ignores the cursor token. */
    check_canvas(1, 0, 0);
    check_standalone_cursor();
    puts("ndl_nwm_routing test passed");
    return 0;
}
