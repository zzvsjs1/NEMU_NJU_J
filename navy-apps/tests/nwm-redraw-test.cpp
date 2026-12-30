#include <nwm.h>
#include <NDL.h>
#include <fcntl.h>
#include <string.h>
#include <sys/framebuffer.h>
#include <sys/mman.h>
#include <unistd.h>

/* Use the real compositor and mapped client, with no host input, launcher
 * executables or physical display. Count the pixels published to NDL. */
static const int width = 400, height = 300;
static uint32_t output[height][width];
static int pixels, writes;
static uint32_t cursor;

extern "C" int NDL_SetCursor(uint32_t shape)
{
    cursor = shape;
    return 0;
}

extern "C" int __wrap_open(const char *, int, ...)
{
    return -1;
}

BDF_Font::BDF_Font(const char *) : w(7), h(13), font{}
{
}

BDF_Font::~BDF_Font()
{
}

extern "C" void NDL_DrawRect(uint32_t *src, int x, int y, int w, int h)
{
    assert(x >= 0 && y >= 0 && w > 0 && h > 0 && x + w <= width && y + h <= height);

    for (int row = 0; row < h; ++row)
    {
        memcpy(&output[y + row][x], src + row * w, w * sizeof(uint32_t));
    }

    pixels += w * h;
    ++writes;
}

static Window *client(WindowManager &manager, int w, int h, uint32_t colour)
{
    Window *win = new Window(&manager, nullptr, nullptr, nullptr);
    win->has_alpha = false;
    win->has_titlebar = true;
    win->title[0] = 0;
    assert(win->resize(w, h));

    void *mapping = mmap(nullptr, w * h * sizeof(uint32_t), PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_SHARED, -1, 0);
    assert(mapping != MAP_FAILED);
    win->fb = static_cast<uint32_t *>(mapping);

    for (int i = 0; i < w * h; ++i)
    {
        win->fb[i] = colour;
    }

    return win;
}

static void expect_records(int fd, const char *expected)
{
    char buf[128];
    ssize_t length = read(fd, buf, sizeof(buf));
    assert(length == (ssize_t)strlen(expected) && !memcmp(buf, expected, (size_t)length));
}

static void check_focus_releases()
{
    WindowManager manager(width, height);
    manager.handle_event("kd ESCAPE\n");
    Window *first = manager.windows[0] = client(manager, 64, 64, 0x110022);
    Window *second = manager.windows[1] = client(manager, 64, 64, 0x998877);
    int a[2], b[2];
    assert(pipe2(a, O_NONBLOCK) == 0 && pipe2(b, O_NONBLOCK) == 0);
    first->write_fd = a[1];
    second->write_fd = b[1];
    first->mouse_events = second->mouse_events = true;
    manager.focus = first;

    /* A release after a focus change belongs to the original key press. */
    manager.handle_event("kd A\n");
    manager.handle_event("kd LALT\n");
    manager.handle_event("kd GRAVE\n");
    manager.handle_event("ku LALT\n");
    assert(manager.focus == second);
    expect_records(a[0], "kd A\nku A\n");
    /* Ignore hardware auto-repeat until the original physical release.
     * A fresh press of that key must still reach the new client. */
    manager.handle_event("kd A\n");
    manager.handle_event("ku A\n");
    manager.handle_event("kd A\n");
    manager.handle_event("ku A\n");
    manager.handle_event("kd B\n");
    manager.handle_event("ku B\n");
    expect_records(b[0], "kd A\nku A\nkd B\nku B\n");

    /* A client that is slow to drain its pipe must not lose the release.
     * Fill the pipe after the press, then let a frame retry the release. */
    manager.handle_event("kd C\n");
    manager.handle_event("kd D\n");
    manager.handle_event("md LEFT 4 19 1\n");
    expect_records(b[0], "kd C\nkd D\nmd LEFT 3 2 1\n");
    char padding[256] = {};
    int bytes = 0;
    while (write(b[1], padding, sizeof(padding)) > 0)
        bytes += sizeof(padding);

    manager.handle_event("A-GRAVE");
    assert(manager.focus == first);
    while (bytes > 0)
    {
        assert(read(b[0], padding, sizeof(padding)) == sizeof(padding));
        bytes -= sizeof(padding);
    }

    manager.handle_event("t");
    expect_records(b[0], "mm 0 0 0\nku C\nku D\n");
    manager.handle_event("ku LALT\n");
    manager.handle_event("kd C\n");
    manager.handle_event("ku C\n");
    manager.handle_event("ku D\n");
    manager.handle_event("mm 4 19 1\n");
    manager.handle_event("mu LEFT 4 19 0\n");
    expect_records(a[0], "mm 3 2 0\n");

    close(a[0]);
    close(a[1]);
    close(b[0]);
    close(b[1]);
}

static void check_cursor()
{
    WindowManager manager(width, height);
    manager.handle_event("kd ESCAPE\n");
    Window *win = new Window(&manager, nullptr, nullptr, nullptr);
    manager.focus = manager.windows[0] = win;
    win->has_titlebar = true;
    win->has_alpha = false;
    win->title[0] = '\0';
    win->move(20, 30);

    int control[2], events[2];
    assert(pipe2(control, O_NONBLOCK) == 0 && pipe2(events, O_NONBLOCK) == 0);
    win->read_fd = control[0];
    win->write_fd = events[1];
    win->fbdev_fd = memfd_create("cursor-test", MFD_CLOEXEC);
    assert(win->fbdev_fd >= 0);

    const char request[] = "96 64 mouse cursor";
    assert(write(control[1], request, sizeof(request) - 1) == sizeof(request) - 1);
    manager.handle_event("t");
    expect_records(events[0], "mmap ok 96 64 cursor\n");
    assert(lseek(win->fbdev_fd, 0, SEEK_END) == (96 * 64 + 1) * 4);
    volatile uint32_t &shape = win->fb[96 * 64];
    assert(shape == FRAMEBUFFER_CURSOR_DEFAULT);

    shape = FRAMEBUFFER_CURSOR_HAND;
    pixels = 0;
    manager.handle_event("t");
    assert(cursor == FRAMEBUFFER_CURSOR_DEFAULT && pixels == 0);
    manager.handle_event("mm 23 50 0\n");
    manager.handle_event("t");
    assert(cursor == FRAMEBUFFER_CURSOR_HAND && pixels == 0);

    /* The client can change the pointer without moving it or drawing pixels. */
    shape = UINT32_MAX;
    manager.handle_event("t");
    assert(cursor == FRAMEBUFFER_CURSOR_DEFAULT && pixels == 0);
    shape = FRAMEBUFFER_CURSOR_ARROW;
    manager.handle_event("t");
    assert(cursor == FRAMEBUFFER_CURSOR_ARROW);

    manager.handle_event("mm 20 50 0\n");
    manager.handle_event("mm 19 50 0\n");
    manager.handle_event("t");
    assert(cursor == FRAMEBUFFER_CURSOR_DEFAULT);
    expect_records(events[0], "mm 2 3 0\nmm 0 0 0\n");

    manager.handle_event("md LEFT 25 50 1\n");
    shape = FRAMEBUFFER_CURSOR_GRABBING;
    manager.handle_event("mm 200 32 1\n");
    manager.handle_event("t");
    assert(cursor == FRAMEBUFFER_CURSOR_GRABBING);
    manager.handle_event("mu LEFT 10 140 0\n");
    manager.handle_event("mm 9 140 0\n");
    manager.handle_event("t");
    assert(cursor == FRAMEBUFFER_CURSOR_DEFAULT);
    expect_records(events[0], "md LEFT 4 3 1\nmm 95 0 1\nmu LEFT 0 63 0\n");

    /* Opening a manager overlay cancels capture without committing a drag. */
    manager.handle_event("md LEFT 25 50 1\n");
    manager.handle_event("t");
    assert(cursor == FRAMEBUFFER_CURSOR_GRABBING);
    manager.handle_event("A-R");
    manager.handle_event("t");
    assert(cursor == FRAMEBUFFER_CURSOR_DEFAULT);
    manager.handle_event("kd ESCAPE\n");
    manager.handle_event("mu LEFT 120 140 0\n");
    expect_records(events[0], "md LEFT 4 3 1\nmm 0 0 0\n");

    close(control[0]);
    close(control[1]);
    close(events[0]);
    close(events[1]);
}

int main()
{
    check_focus_releases();
    check_cursor();
    WindowManager manager(width, height);
    uint32_t finder = output[height - 4][width / 2];
    manager.handle_event("kd ESCAPE\n");

    Window *a = client(manager, 398, 282, 0x110022);
    manager.focus = manager.windows[0] = a;

    writes = 0;
    manager.handle_event("t");
    assert(output[17][1] == 0x110022 && output[298][398] == 0x110022);
    assert(writes <= (height + 15) / 16);

    pixels = 0;
    manager.handle_event("t");
    assert(pixels == 0);

    /* A single changed pixel must reach only its 16x16 output tile. */
    a->fb[20 * a->fw + 20] = 0x123456;
    manager.handle_event("t");
    assert(output[37][21] == 0x123456 && pixels == 16 * 16);

    /* The two ends of a changed span can straddle a tile boundary. */
    a->fb[14] = 0x345678;
    a->fb[15] = 0x56789a;
    manager.handle_event("t");
    assert(output[17][15] == 0x345678 && output[17][16] == 0x56789a);

    Window *b = client(manager, 64, 64, 0x998877);
    manager.focus = manager.windows[1] = b;
    manager.handle_event("t");
    assert(output[37][21] == 0x998877);

    manager.handle_event("kd LALT\n");
    manager.handle_event("kd GRAVE\n");
    manager.handle_event("ku LALT\n");
    manager.handle_event("t");
    assert(manager.focus == a && output[37][21] == 0x123456);

    a->move(-30, -30);
    manager.handle_event("t");
    assert(output[37][21] == 0x110022);

    a->draw();
    delete a;
    manager.focus = manager.windows[0] = nullptr;
    manager.handle_event("t");
    assert(output[37][21] == 0x998877);
    assert(output[height - 4][width / 2] != finder);

    /* When the switcher shrinks, its transparent margins must expose the
     * windows below, even if those pixels did not change themselves. */
    uint32_t underneath = output[140][120];
    Window *c = client(manager, 64, 64, 0x223344);
    c->move(270, 0);
    manager.focus = manager.windows[2] = c;
    manager.handle_event("kd LALT\n");
    manager.handle_event("kd GRAVE\n");
    manager.handle_event("t");
    assert(manager.focus == b && output[140][120] != underneath);

    c->draw();
    delete c;
    manager.windows[2] = nullptr;
    manager.handle_event("t");
    assert(output[140][120] == underneath);

    manager.handle_event("ku LALT\n");
    manager.handle_event("t");

    /* The last client may be far away from the launcher. Its vacated area
     * alone does not cover the pixels of the newly visible finder. */
    b->draw();
    delete b;
    manager.focus = manager.windows[1] = nullptr;
    manager.handle_event("t");
    assert(output[height - 4][width / 2] == finder);

    pixels = 0;
    manager.handle_event("t");
    assert(pixels == 0);
    puts("NWM idle, partial update, overlap, focus, move, close and finder restore passed");
}
