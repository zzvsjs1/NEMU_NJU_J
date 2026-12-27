#include <nwm.h>
#include <NDL.h>
#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <sys/framebuffer.h>
#include <sys/wait.h>

#define DECL(n, h) {n, sizeof(n) - 1, &WindowManager::evt_##h},

static struct EventHandler
{
    const char *pattern;
    int length;
    void (WindowManager::*handler)(const char *evt);
} handlers[] = {FOREACH_EVENT(DECL)};

void WindowManager::handle_event(const char *evt)
{
    for (auto &h : handlers)
    {
        if (strncmp(evt, h.pattern, h.length) == 0)
        {
            (this->*h.handler)(evt + h.length);
            break;
        }
    }
}

// ---------- EVENT HANDLERS ----------

void WindowManager::evt_timer(const char *evt)
{
    for (Window *&w : windows)
    {
        if (w && !w->update())
        {
            if (smoke_test)
            {
                smoke_exited++;

                if (!w->smoke_canvas_seen || !WIFEXITED(w->child_status) || WEXITSTATUS(w->child_status) != 0)
                {
                    smoke_failed = true;
                }
            }

            w->draw();

            if (focus == w)
            {
                focus = nullptr;
                leave_client();
            }

            delete w;
            w = nullptr;
        }
    }

    if (!focus)
    {
        for (Window *w : windows)
        {
            if (w)
            {
                set_focus(w);
                break;
            }
        }

        if (!focus)
        {
            /* A small departing window may not cover either overlay. */
            if (!display_appfinder)
            {
                appfinder->draw();
            }

            if (display_switcher)
            {
                switcher->draw();
            }

            display_appfinder = true;
            display_switcher = false;
        }
    }

    render();

    if (smoke_test)
    {
        validate_smoke_canvases();
    }
}

static int ctrl = 0, alt = 0, shift = 0;

static bool send_input(Window *win, const char *buf, size_t length)
{
    /* Both Nanos and native pipes accept these short records atomically.
     * A full pipe drops this event, keeping the rest of the desktop live.
     * A departed reader is reaped by the next timer tick. */
    ssize_t n;

    do
    {
        n = write(win->write_fd, buf, length);
    } while (n < 0 && errno == EINTR);

    if (n < 0 && (errno == EAGAIN || errno == EPIPE))
    {
        return false;
    }

    if (n != (ssize_t)length)
    {
        fprintf(stderr, "nwm: input write failed for pid %d (%d)\n", (int)win->child_pid, n < 0 ? errno : 0);
        return false;
    }

    return true;
}

static void send_key_to_apps(Window *win, const char *key, int down)
{
    if (win->write_fd < 0)
    {
        return;
    }

    char buf[64];
    sprintf(buf, "k%c %s\n", (down ? 'd' : 'u'), key);
    send_input(win, buf, strlen(buf));
}

void WindowManager::launch_selected_app()
{
    const char *command = appfinder->getcmd();

    if (command == nullptr)
        return;

    /* Mouse and keyboard activation share the same spawn and visibility rules. */
    display_appfinder = spawn(command, (const char **)appfinder->getargv()) == nullptr;
    appfinder->draw();
}

void WindowManager::leave_client()
{
    if ((mouse_inside || mouse_captured) && focus && focus->cursor_events && focus->write_fd >= 0)
    {
        /* The existing event stream has no leave record. Clear hover and
         * cancel a drag without synthesising a release that commits it. */
        const char leave[] = "mm 0 0 0\n";
        send_input(focus, leave, sizeof(leave) - 1);
    }

    mouse_inside = mouse_captured = false;
}

void WindowManager::update_cursor()
{
    uint32_t shape = FRAMEBUFFER_CURSOR_DEFAULT;

    if ((mouse_inside || mouse_captured) && focus && focus->cursor_events && focus->fb && !display_appfinder && !display_switcher)
    {
        /* The client can update this aligned word independently of the pixels.
         * Read it once before validating it against the device ABI. */
        const volatile uint32_t *shared = focus->fb;
        uint32_t requested = shared[focus->fw * focus->fh];

        if (requested < FRAMEBUFFER_CURSOR_COUNT)
        {
            shape = requested;
        }
    }

    if (NDL_SetCursor(shape) < 0 && shape != FRAMEBUFFER_CURSOR_DEFAULT)
    {
        NDL_SetCursor(FRAMEBUFFER_CURSOR_DEFAULT);
    }
}

void WindowManager::evt_mouse(const char *evt)
{
    /* The dispatcher consumes the common 'm' prefix of md, mu, mm and mw. */
    const char type = *evt;
    char button[16];
    int x, y, buttons, dx, dy;

    if (type == 'd' || type == 'u')
    {
        if (sscanf(evt + 1, "%15s %d %d %d", button, &x, &y, &buttons) != 4)
        {
            return;
        }
    }
    else if (type == 'm')
    {
        if (sscanf(evt + 1, "%d %d %d", &x, &y, &buttons) != 3)
        {
            return;
        }
    }
    else if (type == 'w')
    {
        if (sscanf(evt + 1, "%d %d %d %d %d", &dx, &dy, &x, &y, &buttons) != 5)
        {
            return;
        }
    }
    else
    {
        return;
    }

    if (display_appfinder)
    {
        if (type == 'd' && !strcmp(button, "LEFT") && appfinder->select_at(x, y))
        {
            launch_selected_app();
        }

        return;
    }

    if (!focus || !focus->mouse_events || display_switcher || focus->write_fd < 0)
    {
        return;
    }

    /* Only the manager translates managed canvas coordinates. A left drag
     * started here continues across the title bar and other windows. */
    x -= focus->x + focus->dx;
    y -= focus->y + focus->dy;

    const bool inside = x >= 0 && x < focus->fw && y >= 0 && y < focus->fh;
    const bool left = (type == 'd' || type == 'u') && !strcmp(button, "LEFT");

    if (!inside)
    {
        if (!mouse_captured)
        {
            leave_client();
            return;
        }

        if (type != 'm' && !(type == 'u' && left))
        {
            return;
        }

        x = x < 0 ? 0 : x >= focus->fw ? focus->fw - 1 : x;
        y = y < 0 ? 0 : y >= focus->fh ? focus->fh - 1 : y;
    }

    mouse_inside = inside && focus->cursor_events;

    if ((type == 'u' && left) || (type == 'm' && !(buttons & 1)))
    {
        mouse_captured = false;
    }

    char buf[64];
    int length;

    if (type == 'w')
    {
        length = snprintf(buf, sizeof(buf), "mw %d %d %d %d %d\n", dx, dy, x, y, buttons);
    }
    else if (type == 'm')
    {
        length = snprintf(buf, sizeof(buf), "mm %d %d %d\n", x, y, buttons);
    }
    else
    {
        length = snprintf(buf, sizeof(buf), "m%c %s %d %d %d\n", type, button, x, y, buttons);
    }

    if (length > 0 && (size_t)length < sizeof(buf) && send_input(focus, buf, (size_t)length))
    {
        if (type == 'd' && left && focus->cursor_events)
        {
            mouse_captured = true;
        }
    }
}

void WindowManager::evt_keydown(const char *evt)
{
    char key[20];

    if (sscanf(evt, "%19s", key) != 1)
        return;

    if (strcmp(key, "LALT") == 0)
    {
        alt = 1;
        return;
    }

    if (strcmp(key, "LCTRL") == 0)
    {
        ctrl = 1;
        return;
    }

    if (strcmp(key, "LSHIFT") == 0 || strcmp(key, "RSHIFT") == 0)
    {
        shift ^= 1;
        return;
    }

    if (ctrl || alt)
    {
        char event[24];
        snprintf(event, sizeof(event), "%s%s%s", ctrl ? "C-" : "", alt ? "A-" : "", key);
        handle_event(event);
    }
    else
    {
        if (display_appfinder)
        {
            if (strcmp(key, "LEFT") == 0)
                appfinder->prev();
            else if (strcmp(key, "TAB") == 0)
                appfinder->next();
            else if (strcmp(key, "RIGHT") == 0)
                appfinder->next();
            else if (strcmp(key, "RETURN") == 0)
            {
                launch_selected_app();
            }
            else if (strcmp(key, "ESCAPE") == 0)
            {
                display_appfinder = false;
                appfinder->draw();
            }
        }
        else if (focus)
        {
            send_key_to_apps(focus, key, true);
        }
    }
}

void WindowManager::evt_keyup(const char *evt)
{
    char key[20];

    if (sscanf(evt, "%19s", key) != 1)
        return;

    if (strcmp(key, "LALT") == 0)
    {
        alt = 0;

        if (display_switcher)
            switcher->draw();
        display_switcher = false;
        return;
    }

    if (strcmp(key, "LCTRL") == 0)
    {
        ctrl = 0;
        return;
    }

    if (strcmp(key, "LSHIFT") == 0 || strcmp(key, "RSHIFT") == 0)
    {
        shift ^= 1;
        return;
    }

    if (focus && !display_appfinder && !alt)
    {
        send_key_to_apps(focus, key, false);
    }
}

void WindowManager::evt_switch_window(const char *evt)
{
    int i = 0;

    if (!focus)
        return;
    display_switcher = true;

    if (display_appfinder)
    {
        display_appfinder = false;
        appfinder->draw();
    }

    while (windows[i] != focus)
        i++;

    while (1)
    {
        i++;

        if (i >= 16)
            i = 0;

        if (windows[i])
            break;
    }

    set_focus(windows[i]);
}

void WindowManager::evt_moveup_window(const char *evt)
{
    if (focus && focus != appfinder)
    {
        leave_client();
        focus->move(focus->x, focus->y - 10);
    }
}

void WindowManager::evt_movedown_window(const char *evt)
{
    if (focus && focus != appfinder)
    {
        leave_client();
        focus->move(focus->x, focus->y + 10);
    }
}

void WindowManager::evt_moveleft_window(const char *evt)
{
    if (focus && focus != appfinder)
    {
        leave_client();
        focus->move(focus->x - 10, focus->y);
    }
}

void WindowManager::evt_moveright_window(const char *evt)
{
    if (focus && focus != appfinder)
    {
        leave_client();
        focus->move(focus->x + 10, focus->y);
    }
}

void WindowManager::evt_appfinder(const char *evt)
{
    if (!display_switcher)
    {
        leave_client();
        display_appfinder = true;
        appfinder->draw();
    }
}
