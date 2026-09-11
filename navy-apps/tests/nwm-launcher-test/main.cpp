#include <nwm.h>
#include <NDL.h>
#include <string.h>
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

    check_launcher(width, height, true);
    check_launcher(width, height, false);

    NDL_Quit();
    puts("NWM_LAUNCHER_TEST: PASS");
    return 0;
}
