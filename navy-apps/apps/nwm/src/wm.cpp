#include <nwm.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <NDL.h>
#if defined(__NAVY__) && !defined(__ISA_NATIVE__)
#include <navy/app.h>
#endif

const int tile_shift = 4;

WindowManager::WindowManager(int width, int height) : w(width), h(height)
{
    tw = w / (1 << tile_shift) + 1;
    th = h / (1 << tile_shift) + 1;
    changed = new bool[tw * th];
    memset(changed, 0, tw * th);
    fb = new uint32_t[w * h];
    font = new BDF_Font("/share/fonts/Courier-7.bdf");
    title_font = new BDF_Font("/share/fonts/Courier-8.bdf");
    focus = nullptr;
    display_switcher = false;
    display_appfinder = true;
    smoke_test = smoke_failed = false;
    smoke_validated = smoke_exited = 0;
    memset(windows, 0, sizeof(windows));
    background = new BgImage(this, width, height);
    switcher = new WindowSwitcher(this, width, height);
    appfinder = new AppFinder(this);
    render();
}

WindowManager::~WindowManager()
{
    delete[] fb;
    delete[] changed;
    delete font;
    delete title_font;
    delete background;
    delete switcher;
    delete appfinder;

    for (Window *win : windows)
        delete win;
}

Window *WindowManager::spawn(const char *path, const char *argv[])
{
    static int wx = 0, wy = 0;
    // A client can check a requested mode before negotiating its own canvas.
    char display_size[48];
    snprintf(display_size, sizeof(display_size), "NWM_DISPLAY_SIZE=%dx%d", w, h);
    char navyhome[128];
    const char *home = getenv("NAVY_HOME");
    snprintf(navyhome, sizeof(navyhome), "NAVY_HOME=%s", home ? home : "");
#ifdef __ISA_NATIVE__
    char ld_preload[256];
    snprintf(ld_preload, sizeof(ld_preload), "LD_PRELOAD=%s/libs/libos/build/native.so", getenv("NAVY_HOME"));
#endif
    const char *envp[] = {
        "NWM_APP=1",
        display_size,
        smoke_test ? "NWM_SMOKE_TEST=1" : "NWM_SMOKE_TEST=0",
#ifdef __ISA_NATIVE__
        ld_preload,
#endif
        navyhome,
        NULL,
    };

    for (Window *&win : windows)
    {
        if (!win)
        {
            win = new Window(this, path, argv, envp);

            if (win->child_pid < 0)
            {
                delete win;
                win = nullptr;
                return nullptr;
            }

            set_focus(win);
            win->move(wx, wy);
            wx += 30;
            wy += 20;
            return win;
        }
    }

    return nullptr;
}

void WindowManager::render()
{
    update_cursor();

    /* Finish marking tiles before compositing. Changes in the switcher's
     * transparent margins can expose previously covered windows. */
    if (focus && display_switcher)
    {
        switcher->sync();
    }

    draw_window(background);

    if (focus)
    {
        for (auto *win : windows)
        {
            if (win && win != focus)
            {
                draw_window(win);
            }
        }

        draw_window(focus);

        if (display_switcher)
        {
            draw_window(switcher);
        }
    }

    if (display_appfinder)
    {
        draw_window(appfinder);
    }

    const int T = 1 << tile_shift;

    for (int y = 0; y < th; y++)
    {
        for (int x = 0; x < tw; x++)
        {
            if (changed[x + y * tw])
            {
                int n = 1;

                while (x + n < tw && changed[x + n + y * tw])
                {
                    n++;
                }

                int x1 = x * T, y1 = y * T;
                int columns = x1 + n * T > w ? w - x1 : n * T;
                int rows = y1 + T > h ? h - y1 : T;
                uint32_t *src = fb + y1 * w + x1;

                /* NDL accepts packed pixels. A whole tile row is already
                 * contiguous, so send it with one framebuffer write. */
                if (columns == w)
                {
                    NDL_DrawRect(src, 0, y1, w, rows);
                }
                else
                {
                    for (int i = 0; i < rows; ++i)
                    {
                        NDL_DrawRect(src + i * w, x1, y1 + i, columns, 1);
                    }
                }

                x += n - 1;
            }
        }
    }

    memset(changed, false, tw * th);
}

void WindowManager::validate_smoke_canvases()
{
    for (Window *win : windows)
    {
        if (!win || win->smoke_canvas_seen || !win->fb || !win->canvas)
            continue;

        if (win->fw != 96 || win->fh != 64)
        {
            smoke_failed = true;
            return;
        }

        /*
         * The clients paint different solid colours and wait for this reply.
         * Checking every shared pixel proves fd 5 writes reached the manager;
         * checking the composited top-left client pixel also covers rendering.
         */
        const uint32_t colour = (win->child_pid & 1) ? 0x00cc6633 : 0x003399cc;
        const volatile uint32_t *pixels = win->fb;
        bool ready = true;

        for (int i = 0; i < win->fw * win->fh; i++)
        {
            if (pixels[i] != colour)
            {
                ready = false;
                break;
            }
        }

        const int sample_x = win->x + win->dx;
        const int sample_y = win->y + win->dy;

        if (!ready || sample_x < 0 || sample_y < 0 || sample_x >= w || sample_y >= h ||
            fb[sample_y * w + sample_x] != colour)
            continue;

        const char reply[] = "nwm smoke ok\n";

        if (write(win->write_fd, reply, sizeof(reply) - 1) != sizeof(reply) - 1)
        {
            smoke_failed = true;
            return;
        }

        win->smoke_canvas_seen = true;
        smoke_validated++;
        printf("NWM_SMOKE_TEST: canvas verified pid=%d\n", (int)win->child_pid);
    }
}

void WindowManager::set_focus(Window *win)
{
    leave_client();

    if (focus == win)
        return;

    if (focus)
    {
        release_keys();
        focus->draw();
    }

#if defined(__NAVY__) && !defined(__ISA_NATIVE__)
    /* NWM still owns the physical input and framebuffer. The foreground
     * window supplies the scheduled group and the audible PCM stream. */
    if (navy_focus_group(win ? win->child_pid : 0) < 0)
        perror("nwm: focus");
#endif

    focus = win;

    if (focus)
    {
        focus->draw();
    }
}

void WindowManager::draw_window(Window *win)
{
    if (!win->canvas)
    {
        return;
    }

    /* Clip at tile boundaries, then composite contiguous rows. Only manager
     * overlays use the high byte as a transparent-pixel marker. */
    const int T = 1 << tile_shift;

    for (int y = 0; y < th; ++y)
    {
        int top = y * T > win->y ? y * T : win->y;
        int bottom = (y + 1) * T;

        if (bottom > h)
        {
            bottom = h;
        }

        if (bottom > win->y + win->h)
        {
            bottom = win->y + win->h;
        }

        if (bottom <= top)
        {
            continue;
        }

        for (int x = 0; x < tw; ++x)
        {
            if (!changed[y * tw + x])
            {
                continue;
            }

            int left = x * T > win->x ? x * T : win->x;
            int right = (x + 1) * T;

            if (right > w)
            {
                right = w;
            }

            if (right > win->x + win->w)
            {
                right = win->x + win->w;
            }

            if (right <= left)
            {
                continue;
            }

            for (int row = top; row < bottom; ++row)
            {
                const uint32_t *src = win->canvas + (row - win->y) * win->w + (left - win->x);
                uint32_t *dst = fb + row * w + left;

                for (int i = 0; i < right - left; ++i)
                {
                    if (!win->has_alpha || !(src[i] >> 24))
                    {
                        dst[i] = src[i];
                    }
                }
            }
        }
    }
}

void WindowManager::mark_dirty(int x, int y)
{
    if (x >= 0 && y >= 0 && x < w && y < h)
    {
        changed[tw * (y >> tile_shift) + (x >> tile_shift)] = true;
    }
}

void WindowManager::mark_rect(int x, int y, int width, int height)
{
    if (width <= 0 || height <= 0 || x >= w || y >= h || x <= -width || y <= -height)
    {
        return;
    }

    /* Clip in screen coordinates before rounding out to complete tiles.
     * A moved window may straddle any edge, including a negative origin. */
    int left = (x < 0 ? 0 : x) >> tile_shift;
    int top = (y < 0 ? 0 : y) >> tile_shift;
    int right = (x + width > w ? w - 1 : x + width - 1) >> tile_shift;
    int bottom = (y + height > h ? h - 1 : y + height - 1) >> tile_shift;

    for (int ty = top; ty <= bottom; ++ty)
    {
        for (int tx = left; tx <= right; ++tx)
        {
            changed[tw * ty + tx] = true;
        }
    }
}
