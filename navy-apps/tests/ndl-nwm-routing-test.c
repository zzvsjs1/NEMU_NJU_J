#define _GNU_SOURCE

#include <assert.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <NDL.h>

static uint32_t canvas[12];
static unsigned canvas_map_calls, canvas_unmap_calls;
static int canvas_mapped;

/* NULL chunks model EAGAIN between fragments; reads never add a terminator. */
static const char *input_chunks[16];
static size_t input_count, input_index, input_offset;
static unsigned read_calls;

static void set_input(const char *const chunks[], size_t count)
{
    assert(count <= sizeof(input_chunks) / sizeof(input_chunks[0]));
    memcpy(input_chunks, chunks, count * sizeof(*chunks));
    input_count = count;
    input_index = input_offset = read_calls = 0;
}

static int negotiate_size;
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
    (void)path;
    (void)flags;
    /* Managed clients must never reopen the physical event or framebuffer device. */
    assert(0 && "NWM client attempted to open a physical device");
    return -1;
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
    if (fd == 4)
    {
        const char *request = negotiate_size ? "0 0" : "4 3";
        assert(length == 3 && memcmp(buffer, request, 3) == 0);
        const char *explicit_reply[] = {"mmap ok\nkd A\nku A\n"};
        const char *negotiated_reply[] = {"mm", NULL, "ap ok 4", " 3\nkd A\nku A\n"};

        if (negotiate_size)
            set_input(negotiated_reply, sizeof(negotiated_reply) / sizeof(*negotiated_reply));
        else
            set_input(explicit_reply, sizeof(explicit_reply) / sizeof(*explicit_reply));
        return (ssize_t)length;
    }

    /* A managed redraw must remain in user space so its process is pre-emptible. */
    assert(0 && "Managed canvas pixels must use the shared mapping, not write");
    return -1;
}

off_t lseek(int fd, off_t offset, int whence)
{
    (void)fd;
    (void)offset;
    (void)whence;
    assert(0 && "Managed canvas pixels must use the shared mapping, not lseek");
    return -1;
}

void *mmap(void *address, size_t length, int protection, int flags, int fd, off_t offset)
{
    assert(address == NULL && length == sizeof(canvas));
    assert(protection == (PROT_READ | PROT_WRITE) && flags == MAP_SHARED);
    assert(fd == 5 && offset == 0);
    assert(canvas_map_calls == 0 && !canvas_mapped);

    canvas_map_calls++;
    canvas_mapped = 1;
    return canvas;
}

int munmap(void *address, size_t length)
{
    assert(address == canvas && length == sizeof(canvas));
    assert(canvas_map_calls == 1 && canvas_unmap_calls == 0 && canvas_mapped);

    canvas_unmap_calls++;
    canvas_mapped = 0;
    return 0;
}

int close(int fd)
{
    if (fd == 3)
        events_closed++;
    else if (fd == 4)
        control_closed++;
    else if (fd == 5)
    {
        /* Release the mapping before giving up the canvas descriptor. */
        assert(!canvas_mapped && canvas_unmap_calls == 1);
        framebuffer_closed++;
    }
    else
        assert(0);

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
    const char *coalesced[] = {"kd A\nku A\n"};
    set_input(coalesced, 1);
    expect_event("kd A\n");
    expect_event("ku A\n");

    /* A short caller buffer must leave the complete record available to retry. */
    const char *fragmented[] = {"kd ", NULL, "B\nku", NULL, " B\n"};
    set_input(fragmented, sizeof(fragmented) / sizeof(*fragmented));
    char event[32];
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

static void check_canvas(int request_default_size)
{
    negotiate_size = request_default_size;
    control_closed = framebuffer_closed = events_closed = 0;
    canvas_map_calls = canvas_unmap_calls = 0;
    assert(!canvas_mapped);
    memset(canvas, 0xff, sizeof(canvas));
    assert(NDL_Init(0) == 0);
    int width = request_default_size ? 0 : 4;
    int height = request_default_size ? 0 : 3;
    NDL_OpenCanvas(&width, &height);
    assert(width == 4 && height == 3 && control_closed == 1);
    assert(canvas_map_calls == 1 && canvas_mapped);

    /* Clearing must overwrite the mapped pages, which begin with nonzero data. */
    for (size_t i = 0; i < sizeof(canvas) / sizeof(canvas[0]); i++)
        assert(canvas[i] == 0);

    /* A narrow rectangle has packed source rows but a wider destination stride. */
    uint32_t pixels[] = {1, 2, 3, 4};
    NDL_DrawRect(pixels, 1, 1, 2, 2);
    const uint32_t partial_expected[] = {0, 0, 0, 0, 0, 1, 2, 0, 0, 3, 4, 0};
    assert(memcmp(canvas, partial_expected, sizeof(canvas)) == 0);

    uint32_t full_frame[12];

    for (size_t i = 0; i < sizeof(full_frame) / sizeof(full_frame[0]); i++)
        full_frame[i] = 0x00112200 + (uint32_t)i;

    NDL_DrawRect(full_frame, 0, 0, 4, 3);
    assert(memcmp(canvas, full_frame, sizeof(canvas)) == 0);

    /* Full-width rows still honour a nonzero starting row in the mapping. */
    uint32_t row[] = {0x00abcdef, 0x00123456, 0x00765432, 0x00fedcba};
    NDL_DrawRect(row, 0, 1, 4, 1);
    memcpy(full_frame + 4, row, sizeof(row));
    assert(memcmp(canvas, full_frame, sizeof(canvas)) == 0);

    expect_event("kd A\n");
    expect_event("ku A\n");
    NDL_Quit();
    assert(canvas_unmap_calls == 1 && !canvas_mapped);
    assert(events_closed == 1 && framebuffer_closed == 1);
}

int main(void)
{
    assert(setenv("NWM_APP", "1", 1) == 0);
    check_event_stream();
    check_canvas(0);
    check_canvas(1);
    puts("ndl_nwm_routing test passed");
    return 0;
}
