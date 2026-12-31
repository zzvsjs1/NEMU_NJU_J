#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <nwm.h>
#include <NDL.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>

/* Full-screen terminal redraws are expensive under the slower interpreters. */
static const uint32_t case_timeout_ms = 60000;

static void require(bool condition, const char *mode, const char *message)
{
    if (!condition)
    {
        fprintf(stderr, "NWM_LAUNCHER_TEST: %s: %s\n", mode, message);
        assert(condition);
    }
}

static bool canvas_has_pixels(const Window *window)
{
    if (!window->fb || !window->canvas)
        return false;

    /* The child writes these shared pages independently of the manager. */
    const volatile uint32_t *pixels = window->fb;

    for (int i = 0; i < window->fw * window->fh; i++)
    {
        if ((pixels[i] & 0x00ffffff) != 0)
            return true;
    }

    return false;
}

static void type_command(WindowManager &manager, const char *command)
{
    for (const char *character = command; *character; character++)
    {
        char key[2] = {static_cast<char>(*character - 'a' + 'A'), '\0'};
        const char *key_name = *character == '\n' ? "RETURN" : key;
        char event[32];

        /* Send both edges through the same routing used by physical keys. */
        snprintf(event, sizeof(event), "kd %s\n", key_name);
        manager.handle_event(event);
        snprintf(event, sizeof(event), "ku %s\n", key_name);
        manager.handle_event(event);
    }
}

static void check_mouse_routing(int width, int height, bool request_mouse, bool cursor = false)
{
    WindowManager manager(width, height);
    Window client(&manager, nullptr, nullptr, nullptr);

    int control[2], events[2];
    assert(pipe2(control, O_NONBLOCK) == 0 && pipe2(events, O_NONBLOCK) == 0);
    client.read_fd = control[0];
    client.write_fd = events[1];
    client.has_titlebar = true;
    client.title[0] = '\0';
    client.fbdev_fd = memfd_create("mouse-test", MFD_CLOEXEC);
    assert(client.fbdev_fd >= 0);

    const char *request = cursor ? "96 64 mouse cursor" : request_mouse ? "96 64 mouse" : "96 64";
    assert(write(control[1], request, strlen(request)) == (ssize_t)strlen(request));
    assert(client.update());

    char buf[128];
    const char *reply = cursor ? "mmap ok 96 64 cursor\n" : "mmap ok\n";
    assert(read(events[0], buf, sizeof(buf)) == (ssize_t)strlen(reply) && !memcmp(buf, reply, strlen(reply)));

    manager.focus = &client;
    client.move(20, 30);

    manager.handle_event("md LEFT 25 51 1\n"); // The launcher is still visible.
    manager.handle_event("kd ESCAPE\n");
    manager.handle_event("md LEFT 21 31 1\n");  // Title bar.
    manager.handle_event("md LEFT 117 47 1\n"); // Past the last column.
    manager.handle_event("md LEFT 21 47 1\n");
    manager.handle_event("mm 23 50 1\n");
    manager.handle_event("mu LEFT 116 110 0\n");
    manager.handle_event("mw 0 -1 21 47 0\n");
    manager.handle_event("kd A\n");

    const char *expected = request_mouse ? "md LEFT 0 0 1\nmm 2 3 1\nmu LEFT 95 63 0\nmw 0 -1 0 0 0\nkd A\n" : "kd A\n";
    ssize_t n = read(events[0], buf, sizeof(buf));
    assert(n == (ssize_t)strlen(expected) && !memcmp(buf, expected, (size_t)n));

    if (cursor)
    {
        /* The 96 x 64 canvas ends at a page boundary. The cursor occupies
         * the following page, which both guest mappings must include. */
        assert(client.fb[96 * 64] == 0);
        manager.handle_event("md LEFT 25 50 1\n");
        manager.handle_event("mm 126 32 1\n");
        manager.handle_event("mm 40 60 1\n");
        manager.handle_event("mu LEFT 0 128 0\n");
        manager.handle_event("mm 0 128 0\n");
        manager.handle_event("mm 23 50 0\n");
        manager.handle_event("mm 20 50 0\n");
        manager.handle_event("mm 19 50 0\n");

        const char drag[] = "md LEFT 4 3 1\nmm 95 0 1\nmm 19 13 1\nmu LEFT 0 63 0\nmm 2 3 0\nmm 0 0 0\n";
        n = read(events[0], buf, sizeof(buf));
        assert(n == sizeof(drag) - 1 && !memcmp(buf, drag, (size_t)n));
    }

    if (request_mouse)
    {
        /* An unresponsive client must not block the manager or leave half
         * an input record in the pipe. Delivery resumes when it drains. */
        memset(buf, '#', sizeof(buf));
        size_t queued = 0;

        while ((n = write(events[1], buf, sizeof(buf))) > 0)
        {
            queued += (size_t)n;
        }

        assert(n < 0 && errno == EAGAIN && queued);

        manager.handle_event("mm 23 50 1\n");
        manager.handle_event("kd A\n");

        while (queued)
        {
            n = read(events[0], buf, sizeof(buf));
            assert(n > 0 && (size_t)n <= queued);
            queued -= (size_t)n;
        }

        manager.handle_event("md LEFT 21 47 1\n");
        const char click[] = "md LEFT 0 0 1\n";
        n = read(events[0], buf, sizeof(buf));
        assert(n == sizeof(click) - 1 && !memcmp(buf, click, (size_t)n));
    }

    manager.focus = nullptr;
    close(control[0]);
    close(control[1]);
    close(events[0]);
    close(events[1]);
}

static void check_launcher(int width, int height, bool use_mouse)
{
    const char *mode = use_mouse ? "mouse" : "keyboard";
    const uint32_t started = NDL_GetTicks();
    WindowManager manager(width, height);

    if (use_mouse)
    {
        /* The private test image installs only Terminal from the catalogue. */
        char event[64];
        snprintf(event, sizeof(event), "md LEFT %d %d 1\n", width / 2, height - 22);
        manager.handle_event(event);
        snprintf(event, sizeof(event), "mu LEFT %d %d 0\n", width / 2, height - 22);
        manager.handle_event(event);
    }
    else
    {
        /* A fresh finder selects Terminal, matching its documented shortcut. */
        manager.handle_event("kd RETURN\n");
        manager.handle_event("ku RETURN\n");
    }

    Window *terminal = nullptr;
    int window_count = 0;

    for (Window *window : manager.windows)
    {
        if (window)
        {
            terminal = window;
            window_count++;
        }
    }

    require(window_count == 1, mode, "the launcher did not create exactly one window");
    require(strcmp(terminal->title, "nterm") == 0, mode, "the launcher selected a different application");
    require(terminal->child_pid > 0, mode, "Terminal has no child process");

    while (!canvas_has_pixels(terminal))
    {
        require(NDL_GetTicks() - started < case_timeout_ms, mode, "Terminal canvas timed out");
        require(terminal->update(), mode, "Terminal exited before drawing its canvas");
    }

    require(terminal->fw == width - 2 * Window::border_px, mode, "incorrect negotiated canvas width");
    require(terminal->fh == height - 2 * Window::border_px - Window::title_px,
            mode, "incorrect negotiated canvas height");
    manager.render();

    /*
     * Opening a window alone does not prove that its keyboard pipe works.
     * Exercise the real terminal's command parser, then require a clean exit.
     * The runner also checks for both NTERM_SELFTEST: PASS messages on stdout.
     */
    type_command(manager, "selftest\nexit\n");

    int status = 0;
    pid_t waited;

    do
    {
        require(NDL_GetTicks() - started < case_timeout_ms, mode, "Terminal command or exit timed out");
        waited = waitpid(terminal->child_pid, &status, WNOHANG);
        require(waited >= 0, mode, "could not wait for Terminal");
    } while (waited == 0);

    /*
     * The canvas has already been checked. Waiting without repainting avoids
     * repeatedly copying a full display while the terminal handles its keys.
     * The manager's destructor still releases the retained window afterwards.
     */
    require(WIFEXITED(status) && WEXITSTATUS(status) == 0,
            mode, "Terminal did not exit successfully");
    printf("NWM_LAUNCHER_TEST: %s: Terminal launched, drew and accepted commands\n", mode);
}

int main()
{
    assert(NDL_Init(0) == 0);

    int width = 0, height = 0;
    NDL_OpenCanvas(&width, &height);
    assert(width > 0 && height > 44);

    check_mouse_routing(width, height, false);
    check_mouse_routing(width, height, true);
    check_mouse_routing(width, height, true, true);
    check_launcher(width, height, true);
    check_launcher(width, height, false);

    NDL_Quit();
    puts("NWM_LAUNCHER_TEST: PASS");
    return 0;
}
