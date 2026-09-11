#include <nwm.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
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
                    smoke_failed = true;
            }

            w->draw();

            if (focus == w)
                focus = nullptr;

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
            display_appfinder = true;
            display_switcher = false;
        }
    }

    render();

    if (smoke_test)
        validate_smoke_canvases();
}

static int ctrl = 0, alt = 0, shift = 0;

static void send_key_to_apps(Window *win, const char *key, int down)
{
    if (win->write_fd < 0)
        return;

    char buf[64];
    sprintf(buf, "k%c %s\n", (down ? 'd' : 'u'), key);
    write(win->write_fd, buf, strlen(buf));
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

void WindowManager::evt_mousedown(const char *evt)
{
    if (!display_appfinder)
        return;

    char button[16];
    int mouse_x, mouse_y, buttons;

    if (sscanf(evt, "%15s %d %d %d", button, &mouse_x, &mouse_y, &buttons) != 4 ||
        strcmp(button, "LEFT") != 0)
        return;

    /* Device coordinates cover the whole display, as do the finder hit boxes. */
    if (appfinder->select_at(mouse_x, mouse_y))
        launch_selected_app();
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
        focus->move(focus->x, focus->y - 10);
    }
}

void WindowManager::evt_movedown_window(const char *evt)
{
    if (focus && focus != appfinder)
    {
        focus->move(focus->x, focus->y + 10);
    }
}

void WindowManager::evt_moveleft_window(const char *evt)
{
    if (focus && focus != appfinder)
    {
        focus->move(focus->x - 10, focus->y);
    }
}

void WindowManager::evt_moveright_window(const char *evt)
{
    if (focus && focus != appfinder)
    {
        focus->move(focus->x + 10, focus->y);
    }
}

void WindowManager::evt_appfinder(const char *evt)
{
    if (!display_switcher)
    {
        display_appfinder = true;
        appfinder->draw();
    }
}
