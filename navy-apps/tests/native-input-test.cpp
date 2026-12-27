#include <SDL2/SDL.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/framebuffer.h>
#include <sys/ioctl.h>

/* Run with libos/build/native.so preloaded. The offscreen SDL driver supports
 * event injection. The dummy driver exercises headless operation without SDL. */
static void expect_record(int fd, const char *expected)
{
    char record[64];
    const Uint32 start = SDL_GetTicks();
    ssize_t n;
    do
    {
        n = read(fd, record, sizeof(record));
        assert(n >= 0);
        assert(SDL_GetTicks() - start < 2000);
        if (n == 0)
            SDL_Delay(1);
    } while (n == 0);

    assert((size_t)n == strlen(expected));
    assert(memcmp(record, expected, n) == 0);
}

int main()
{
    char buffer[64];
    /* A closed framebuffer descriptor may be reused for an input device. */
    FramebufferInfo info = {};
    int display = open("/dev/framebuffer", O_WRONLY | O_CLOEXEC);
    assert(display >= 0 && ioctl(display, FRAMEBUFFER_GET_INFO, &info) == 0);
    assert(info.width > 0 && info.height > 0);
    assert(close(display) == 0);

    /* Runtime flags and lengths exercise the checked glibc entry points on
     * hosts that enable fortified calls in optimised builds. */
    volatile int flags = O_RDONLY | O_CLOEXEC;
    volatile size_t capacity = sizeof(buffer);
    int keyboard = open("/dev/keyboard", flags);
    int mouse = open("/dev/mouse", O_RDONLY | O_CLOEXEC);
    assert(keyboard >= 0 && mouse >= 0 && keyboard != mouse);
    assert(fcntl(keyboard, F_GETFD) == FD_CLOEXEC);
    assert(fcntl(mouse, F_GETFD) == FD_CLOEXEC);
    display = open("/dev/framebuffer", O_WRONLY | O_CLOEXEC);
    assert(display >= 0 && display != keyboard && display != mouse);
    assert(ioctl(display, FRAMEBUFFER_GET_INFO, &info) == 0);
    assert(close(display) == 0);
    assert(open("/dev/events", O_RDONLY) == -1);
    assert(open("/dev/keyboard", O_WRONLY) == -1 && errno == EACCES);
    assert(open("/dev/mouse", O_RDWR) == -1 && errno == EACCES);
    assert(open("/dev/mouse", O_DIRECTORY) == -1 && errno == ENOTDIR);
    assert(read(keyboard, buffer, capacity) == 0);
    assert(read(mouse, buffer, sizeof(buffer)) == 0);

    if (getenv("SDL_VIDEODRIVER") && strcmp(getenv("SDL_VIDEODRIVER"), "dummy") == 0)
    {
        assert(!SDL_WasInit(SDL_INIT_EVENTS));
        assert(close(keyboard) == 0 && close(mouse) == 0);
        puts("headless native input test passed");
        return 0;
    }

    SDL_Event event = {};
    event.type = SDL_MOUSEMOTION;
    event.motion.x = 12;
    event.motion.y = 34;
    event.motion.state = SDL_BUTTON_RMASK;
    assert(SDL_PushEvent(&event) == 1);

    event = {};
    event.type = SDL_KEYDOWN;
    event.key.keysym.scancode = SDL_SCANCODE_A;
    assert(SDL_PushEvent(&event) == 1);
    expect_record(keyboard, "kd A\n");
    assert(read(keyboard, buffer, sizeof(buffer)) == 0);
    assert(read(mouse, buffer, 0) == 0);
    /* Keep this invalid buffer a runtime input for fortified glibc builds. */
    void *volatile missing_buffer = nullptr;
    assert(read(mouse, missing_buffer, 1) == -1 && errno == EFAULT);
    expect_record(mouse, "mm 12 34 4\n");

    event.type = SDL_KEYUP;
    assert(SDL_PushEvent(&event) == 1);
    event = {};
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 45;
    event.button.y = 67;
    assert(SDL_PushEvent(&event) == 1);
    event.type = SDL_MOUSEBUTTONUP;
    assert(SDL_PushEvent(&event) == 1);
    event = {};
    event.type = SDL_MOUSEWHEEL;
    event.wheel.x = -1;
    event.wheel.y = 2;
    assert(SDL_PushEvent(&event) == 1);
    expect_record(mouse, "md LEFT 45 67 5\n");
    expect_record(mouse, "mu LEFT 45 67 4\n");
    expect_record(mouse, "mw -1 2 45 67 4\n");
    assert(read(mouse, buffer, sizeof(buffer)) == 0);

    int second = open("/dev/keyboard", O_RDONLY);
    assert(second >= 0 && second != keyboard);
    assert(close(keyboard) == 0);
    assert(read(keyboard, buffer, sizeof(buffer)) == -1 && errno == EBADF);
    assert(read(second, buffer, 0) == 0);
    expect_record(second, "ku A\n");
    assert(close(mouse) == 0);

    mouse = open("/dev/mouse", O_RDONLY);
    assert(mouse >= 0 && read(mouse, buffer, sizeof(buffer)) == 0);

    /* A keyboard-only reader can leave a long backlog of motion. The final
     * key is a barrier ensuring that the click has already been processed. */
    event = {};
    event.type = SDL_MOUSEMOTION;
    for (int i = 0; i < 4096; i++)
    {
        event.motion.x = i % 200;
        assert(SDL_PushEvent(&event) == 1);
    }

    event = {};
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.button = SDL_BUTTON_MIDDLE;
    event.button.x = 22;
    event.button.y = 33;
    assert(SDL_PushEvent(&event) == 1);
    event = {};
    event.type = SDL_KEYDOWN;
    event.key.keysym.scancode = SDL_SCANCODE_Z;
    assert(SDL_PushEvent(&event) == 1);
    expect_record(second, "kd Z\n");

    ssize_t n;
    do
    {
        n = read(mouse, buffer, sizeof(buffer));
        assert(n > 0);
    } while (memcmp(buffer, "mm ", 3) == 0);

    const char click[] = "md MIDDLE 22 33 2\n";
    assert((size_t)n == strlen(click) && memcmp(buffer, click, n) == 0);
    event.type = SDL_KEYUP;
    assert(SDL_PushEvent(&event) == 1);
    event = {};
    event.type = SDL_MOUSEWHEEL;
    event.wheel.y = -1;
    assert(SDL_PushEvent(&event) == 1);
    expect_record(mouse, "mw 0 -1 22 33 2\n");
    assert(read(second, buffer, 2) == 2 && memcmp(buffer, "ku", 2) == 0);
    assert(read(second, buffer, sizeof(buffer)) == 0);
    assert(close(second) == 0);
    assert(close(mouse) == 0);
    puts("native input test passed");
}
