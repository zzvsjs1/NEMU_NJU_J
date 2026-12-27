#ifndef __WINIMPL_H__
#define __WINIMPL_H__

#include <nwm.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *nterm_argv[] = {"/bin/nterm", NULL};
static const char *nslider_argv[] = {"/bin/nslider", NULL};
static const char *fceux_argv[] = {"/bin/fceux", NULL};
static const char *pal_argv[] = {"/bin/pal", NULL};
static const char *nplayer_argv[] = {"/bin/nplayer", NULL};
static const char *music_player_argv[] = {"/bin/NavyMusicPlayer", NULL};
static const char *typing_argv[] = {"/bin/typing-game", NULL};
static const char *onscripter_argv[] = {"/bin/onscripter", "-r", "/share/games/onscripter/clannad", NULL};

static const struct
{
    const char *name;
    const char *bin;
    const char *const *argv;
} default_apps[] = {
    {"Terminal", nterm_argv[0], nterm_argv},
    {"NSlider", nslider_argv[0], nslider_argv},
    {"Typing Game", typing_argv[0], typing_argv},
    {"FCEUX", fceux_argv[0], fceux_argv},
    {"NPlayer", nplayer_argv[0], nplayer_argv},
    {"Pal", pal_argv[0], pal_argv},
    {"ONScripter", onscripter_argv[0], onscripter_argv},
    {"Navy\nMusic\nPlayer", music_player_argv[0], music_player_argv},
};

class BgImage : public Window
{
  public:
    BgImage(WindowManager *wm, int width, int height) : Window(wm, nullptr, nullptr, nullptr)
    {
        move(0, 0);
        resize(width, height);

        for (int x = 0; x < w; x++)
            for (int y = 0; y < h; y++)
            {
                uint8_t r = 255 - x * x * 256 / w / w;
                uint8_t g = 255 - y * y * 256 / h / h;
                uint8_t b = 255 - (x * x + y * y) * 256 / (w + h) / (w + h);

                uint32_t col = (r << 16) | (g << 8) | b;
                draw_px(x, y, col);
            }
    }
};

class WindowSwitcher : public Window
{
    bool visible;
    int last_n;

    void project(Window *win, int basex, int basey, int w, int h)
    {
        if (win->canvas == nullptr || win->w <= 0 || win->h <= 0)
            return;

        int w1, h1;

        if (win->h * w <= h * win->w)
        {
            w1 = w;
            h1 = win->h * w / win->w;
        }
        else
        {
            w1 = win->w * h / win->h;
            h1 = h;
        }

        for (int x = 0; x < w1; x++)
            for (int y = 0; y < h1; y++)
            {
                uint32_t col = win->canvas[(y * win->h / h1) * win->w + (x * win->w / w1)];
                col &= 0xffffff;
                //if (col & 0xff000000) {
                //  col = border_col;
                //}
                draw_px(basex + x + (w - w1) / 2, basey + y + (h - h1) / 2, col);
            }
    }

    static const int preview_px = 72, preview_pad = 5, preview_border = 10;

  public:
    WindowSwitcher(WindowManager *wm, int width, int height) : Window(wm, nullptr, nullptr, nullptr)
    {
        (void)height;
        resize(width, preview_px + 2 * preview_pad);
        visible = true;
        last_n = -1;
    }

    void sync()
    {
        if (visible)
        {
            int n = 0;

            for (Window *win : wm->windows)
                if (win)
                    n++; // number of windows

            int w1 = n * (2 * preview_pad + preview_px) + 2 * preview_border, base = (w - w1) / 2;

            if (n != last_n)
            {
                last_n = n;

                for (int i = 0; i < base; i++)
                    for (int j = 0; j < h; j++)
                    {
                        draw_px(i, j, 0xff000000);
                        draw_px(w - i - 1, j, 0xff000000);
                    }
            }

            for (int i = 0; i < w1; i++)
                for (int j = 0; j < h; j++)
                    draw_px(base + i, j, 0xc4c4c4);

            draw_px(base, 0, 0xff000000);
            draw_px(base + w1 - 1, 0, 0xff000000);
            draw_px(base, h - 1, 0xff000000);
            draw_px(base + w1 - 1, h - 1, 0xff000000);

            int x = preview_pad + (w - w1) / 2 + preview_border;

            for (Window *win : wm->windows)
            {
                if (win == wm->focus)
                {
                    for (int i = 0; i < preview_px + 4; i++)
                        for (int j = 0; j < preview_px + 4; j++)
                            if ((i == 0 || i == preview_px + 3) && (j == 0 || j == preview_px + 3))
                            {
                            }
                            else
                            {
                                draw_px(x + i - 2, preview_pad + j - 2, 0x81bef7);
                            }
                }

                if (win)
                {
                    project(win, x, preview_pad, preview_px, preview_px);
                    x += preview_px + 2 * preview_pad;
                }
            }
        }

        center();
    }
};

class AppFinder : public Window
{
    static const int item_size = 38, item_pad = 6, icon_size = 32;
    static const int catalogue_size = sizeof(default_apps) / sizeof(default_apps[0]);
    int available_indices[catalogue_size];
    int n, cur, cutline;

    static bool is_installed(const char *path)
    {
        /*
         * Native Navy redirects open(), but not pathname stat(). Checking the
         * opened descriptor therefore finds the same file that execve() uses
         * on both native Navy and Nanos-lite. Directories are not launchable.
         */
        const int fd = open(path, O_RDONLY | O_CLOEXEC);

        if (fd < 0)
            return false;

        struct stat status;
        const bool installed = fstat(fd, &status) == 0 && S_ISREG(status.st_mode);
        close(fd);
        return installed;
    }

  public:
    // TODO: read icons and commands from a configuration file.
    AppFinder(WindowManager *wm) : Window(wm, nullptr, nullptr, nullptr)
    {
        n = 0;
        cur = 0;

        /* Keep catalogue order whilst omitting applications absent from this image. */
        for (int i = 0; i < catalogue_size; i++)
        {
            if (is_installed(default_apps[i].bin))
                available_indices[n++] = i;
        }

        const int width = n > 0
            ? item_size * n + item_pad * (n + 1)
            : wm->font->w * strlen("No apps installed") + 2 * item_pad;
        resize(width, item_size + item_pad);
        move((wm->w - w) / 2, wm->h - h + 1);

        cutline = h * 1 / 2;

        for (int x = 0; x < w; x++)
        {
            for (int y = 0; y < h; y++)
            {
                if (y >= cutline)
                {
                    draw_px(x, y, border_col);
                }
                else
                {
                    draw_px(x, y, 0xff000000);
                }
            }
        }

        sync();
    }

    void draw_item(int idx, int x, int y)
    {
        BDF_Font *font = wm->font;

        if (idx == cur)
        {
            for (int i = 0; i < item_size; i++)
            {
                for (int j = 0; j < item_size; j++)
                {
                    draw_px(x + i, y + j, 0xc0c0f0);
                }
            }
        }
        else
        {
            for (int i = 0; i < item_size; i++)
                for (int j = 0; j < item_size; j++)
                {
                    if (y + j >= cutline)
                    {
                        draw_px(x + i, y + j, border_col);
                    }
                    else
                    {
                        draw_px(x + i, y + j, 0xff000000);
                    }
                }
        }

        const char *name = default_apps[available_indices[idx]].name;
        const bool multiline = strchr(name, '\n') != nullptr;
        const int icon_width = multiline ? item_size - 2 : icon_size;
        const int icon_dx = (item_size - icon_width) / 2;
        const int icon_dy = (item_size - icon_size) / 2;

        for (int i = 0; i < icon_width; i++)
            for (int j = 0; j < icon_size; j++)
            {
                draw_px(x + icon_dx + i, y + icon_dy + j, 0xf0f0f0);
            }

        if (multiline)
        {
            // Courier-7 uses at most nine ink rows for these letters. Reuse the
            // blank margins to fit three centred lines in the existing slot.
            const int line_height = 10;

            for (int dy = 0; *name && icon_dy + dy + font->h <= item_size; dy += line_height)
            {
                const int length = strcspn(name, "\n");
                const int width = length * font->w;
                const int left = (item_size - width) / 2;

                for (int i = 0; i < length; i++)
                {
                    // On a wide line, distribute glyphs between the slot edges.
                    // The extra pixel keeps the last two letters separate.
                    const int dx = width <= icon_width || length == 1
                        ? left + i * font->w
                        : i * (item_size - font->w) / (length - 1);
                    draw_ch(font, x + dx, y + icon_dy + dy, name[i], 0x0);
                }

                name += length;
                if (*name)
                    name++;
            }

            return;
        }

        int dx = 0, dy = 0;

        for (const char *p = name; *p; p++)
        {
            if (dx + font->w >= icon_size)
            {
                dx = 0;
                dy += font->h;
            }

            if (dy + font->h >= icon_size)
                break;
            draw_ch(font, x + icon_dx + dx, y + icon_dy + dy, *p, 0x0);
            dx += font->w;
        }
    }

    void sync()
    {
        if (n == 0)
        {
            for (int x = 0; x < w; x++)
                for (int y = 0; y < h; y++)
                    draw_px(x, y, border_col);

            int text_x = item_pad;

            for (const char *p = "No apps installed"; *p; p++)
            {
                draw_ch(wm->font, text_x, (h - wm->font->h) / 2, *p, title_col);
                text_x += wm->font->w;
            }

            return;
        }

        int dx = item_pad;
        int dy = item_pad;

        for (int i = 0; i < n; i++)
        {
            draw_item(i, dx, dy);
            dx += item_size + item_pad;
        }
    }

    void prev()
    {
        if (n == 0)
            return;

        cur = (cur - 1 + n) % n;
        sync();
    }

    void next()
    {
        if (n == 0)
            return;

        cur = (cur + 1) % n;
        sync();
    }

    bool select_at(int screen_x, int screen_y)
    {
        if (n == 0 || screen_x < x || screen_x >= x + w ||
            screen_y < y + item_pad || screen_y >= y + item_pad + item_size)
            return false;

        const int local_x = screen_x - x - item_pad;

        if (local_x < 0)
            return false;

        /* Each slot contains an item followed by padding; padding is not a hit. */
        const int slot_width = item_size + item_pad;
        const int selected = local_x / slot_width;

        if (selected >= n || local_x % slot_width >= item_size)
            return false;

        cur = selected;
        sync();
        return true;
    }

    const char *getcmd()
    {
        return n > 0 ? default_apps[available_indices[cur]].bin : nullptr;
    }

    const char *const *getargv()
    {
        return n > 0 ? default_apps[available_indices[cur]].argv : nullptr;
    }
};

#endif
