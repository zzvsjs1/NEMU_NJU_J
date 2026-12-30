#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <nwm.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/framebuffer.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <errno.h>
#ifdef __ISA_NATIVE__
#include <sys/prctl.h>
#include <signal.h>
#elif defined(__NAVY__)
#include <navy/app.h>
#endif

void Window::draw_raw_px(int x, int y, uint32_t color)
{
    if (x >= 0 && y >= 0 && x < w && y < h)
    {
        wm->mark_dirty(this->x + x, this->y + y);
        canvas[x + y * w] = color;
    }
}

void Window::draw_px(int x, int y, uint32_t color)
{
    draw_raw_px(x + dx, y + dy, color);
}

void Window::draw_ch(BDF_Font *font, int x, int y, char ch, uint32_t color)
{
    uint32_t *bm = font->font[ch];

    if (!bm)
        return;
    for (int j = 0; j < font->h; j++)
        for (int i = 0; i < font->w; i++)
            if ((bm && ((bm[j] >> i) & 1)))
            {
                draw_px(x + i, y + j, color);
            }
}

void Window::draw_raw_ch(BDF_Font *font, int x, int y, char ch, uint32_t color)
{
    uint32_t *bm = font->font[ch];

    if (!bm)
        return;
    for (int j = 0; j < font->h; j++)
        for (int i = 0; i < font->w; i++)
            if ((bm && ((bm[j] >> i) & 1)))
            {
                draw_raw_px(x + i, y + j, color);
            }
}

void Window::draw()
{
    wm->mark_rect(x, y, w, h);
}

Window::Window(WindowManager *wm, const char *cmd, const char *const *argv, const char **envp)
{
    this->wm = wm;
    x = y = w = h = 0;
    fw = fh = dx = dy = 0;
    canvas = nullptr;
    fb = nullptr;
    child_pid = -1;
    child_status = 0;
    smoke_canvas_seen = false;
    read_fd = write_fd = fbdev_fd = -1;
    nwm_to_app[0] = nwm_to_app[1] = -1;
    app_to_nwm[0] = app_to_nwm[1] = -1;

    if (cmd)
    {
        has_titlebar = true;
        has_alpha = false;
        const char *title = cmd;

        for (const char *p = cmd; *p; p++)
        {
            if (*p == '/')
                title = p + 1;
        }

        snprintf(this->title, sizeof(this->title), "%s", title);

        /* The manager keeps only its two pipe ends after a successful fork. */
        if (pipe2(nwm_to_app, O_NONBLOCK | O_CLOEXEC) < 0 ||
            pipe2(app_to_nwm, O_NONBLOCK | O_CLOEXEC) < 0)
        {
            perror("nwm: pipe2");
            return;
        }

        read_fd = app_to_nwm[0];
        write_fd = nwm_to_app[1];
        fbdev_fd = memfd_create("nwm-fbdev", MFD_CLOEXEC);

        if (fbdev_fd < 0)
        {
            perror("nwm: memfd_create");
            return;
        }

#if defined(__NAVY__) && !defined(__ISA_NATIVE__)
        /* Give a new window its own scheduling group before its first
         * instruction. Descendants of the client continue to share it. */
        pid_t p = navy_spawn_group();
#else
        pid_t p = fork();
#endif

        if (p == 0)
        { // child
#ifdef __ISA_NATIVE__
          // install a parent death signal in the chlid
            int r = prctl(PR_SET_PDEATHSIG, SIGTERM);

            if (r == -1)
            {
                perror("prctl error");
                assert(0);
            }
#endif

            /*
             * Save every source above the reserved ABI descriptors before
             * remapping.  Otherwise an early dup2() could overwrite a source
             * needed for the next descriptor when fd 3, 4 or 5 was initially free.
             */
            const int sources[] = {nwm_to_app[0], app_to_nwm[1], fbdev_fd};
            int saved[3];

            for (int i = 0; i < 3; i++)
            {
                saved[i] = fcntl(sources[i], F_DUPFD_CLOEXEC, 6);

                if (saved[i] < 0)
                    _exit(126);
            }

            for (int i = 0; i < 3; i++)
            {
                if (dup2(saved[i], i + 3) < 0)
                    _exit(126);

                close(saved[i]);
            }

            const int inherited[] = {
                nwm_to_app[0], nwm_to_app[1], app_to_nwm[0], app_to_nwm[1], fbdev_fd,
            };

            for (int fd : inherited)
            {
                if (fd > 5)
                    close(fd);
            }

#ifdef __ISA_NATIVE__
            /* Host SDL may have private descriptors beyond our own pipe ends. */
            const long max_fd = sysconf(_SC_OPEN_MAX);

            for (int fd = 6; fd < max_fd; fd++)
                close(fd);
#endif

            execve(argv[0], (char **)argv, (char **)envp);
            perror("nwm: execve");
            _exit(127);
        }
        else if (p > 0)
        {
            child_pid = p;
            close(nwm_to_app[0]);
            close(app_to_nwm[1]);
            nwm_to_app[0] = app_to_nwm[1] = -1;
        }
        else
        {
            perror("nwm: spawn");
        }
    }
    else
    {
        // an internal window (without title bar)
        has_alpha = true;
        has_titlebar = false;
        read_fd = write_fd = -1;
        fbdev_fd = -1;
    }
}

void Window::move(int x, int y)
{
    draw();
    this->x = x;
    this->y = y;
    draw();
}

void Window::center()
{
    move((wm->w - w) / 2, (wm->h - h) / 2);
}

bool Window::resize(int width, int height)
{
    const bool choose_client_size = width == 0 && height == 0 && has_titlebar;

    if (choose_client_size)
    {
        /* NTerm's zero-size request means a client area that fits this display. */
        width = wm->w - 2 * border_px;
        height = wm->h - 2 * border_px - title_px;
        move(0, 0);
    }

    /* Reject malformed requests before either allocation or pixel indexing. */
    if (width <= 0 || height <= 0 || width > wm->w || height > wm->h)
    {
        fprintf(stderr, "nwm: invalid canvas size %d x %d\n", width, height);
        return false;
    }

    draw();

    if (canvas)
    {
        delete[] canvas;
        canvas = nullptr;
    }

    if (fb != nullptr)
    {
        munmap(fb, fb_bytes);
        fb = nullptr;
    }

    if (has_titlebar)
    {
        this->w = width + border_px * 2;
        this->h = height + border_px * 2 + title_px;
        this->dx = border_px;
        this->dy = title_px + border_px;
    }
    else
    {
        this->w = width;
        this->h = height;
        this->dx = 0;
        this->dy = 0;
    }

    this->fw = width; // frame buffer w/h
    this->fh = height;
    fb_bytes = (size_t)fw * fh * sizeof(uint32_t);

    if (fbdev_fd != -1)
    {
        /* Preserve the pixel-only handshake if the extra word would require
         * a page the guest cannot allocate. Both sides use the agreed length. */
        if (fb_bytes > INT_MAX - sizeof(uint32_t))
        {
            cursor_events = false;
        }

        for (;;)
        {
            const size_t bytes = fb_bytes + (cursor_events ? sizeof(uint32_t) : 0);

            if (ftruncate(fbdev_fd, bytes) == 0)
            {
                void *mapping = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fbdev_fd, 0);

                if (mapping != MAP_FAILED)
                {
                    fb = (uint32_t *)mapping;
                    fb_bytes = bytes;
                    break;
                }
            }

            if (!cursor_events)
            {
                perror("nwm: shared canvas");
                return false;
            }

            cursor_events = false;
        }

        if (cursor_events)
        {
            fb[fw * fh] = FRAMEBUFFER_CURSOR_DEFAULT;
        }
    }

    canvas = new uint32_t[w * h];

    for (int i = 0; i < w; i++)
        for (int j = 0; j < h; j++)
            draw_raw_px(i, j, border_col);

    if (has_titlebar)
    {
        for (int i = 0; i < w; i++)
        {
            for (int j = 0; j < title_px; j++)
            {
                int cx = 100 - 100 * i / w;
                int cy = 100 - 100 * j / title_px;
                uint8_t c = (cx + cy) / 10 + 200;
                draw_raw_px(i, j, (c << 16) | (c << 8) | c);
            }
        }

        int x = (w - strlen(title) * wm->title_font->w) / 2;
        int y = 2;

        for (const char *p = title; *p; p++)
        {
            draw_raw_ch(wm->title_font, x, y, *p, title_col);
            x += wm->title_font->w;
        }

        draw_raw_px(0, 0, 0xff000000);
        draw_raw_px(w - 1, 0, 0xff000000);
    }

    draw();

    if (fbdev_fd != -1)
    {
        /*
         * Release the client only after its window is ready to render. A client
         * may immediately start expensive framebuffer writes on receipt of this
         * reply; sending it earlier can delay our own canvas initialisation.
         */
        char response[64];
        int response_length = choose_client_size || cursor_events
            ? snprintf(response, sizeof(response), "mmap ok %d %d%s\n", width, height, cursor_events ? " cursor" : "")
            : snprintf(response, sizeof(response), "mmap ok\n");

        if (write(write_fd, response, response_length) != response_length)
        {
            return false;
        }
    }

    return true;
}

Window::~Window()
{
    if (canvas)
    {
        delete[] canvas;
        canvas = nullptr;
    }

    if (fb != nullptr)
    {
        munmap(fb, fb_bytes);
        fb = nullptr;
    }

    if (fbdev_fd != -1)
    {
        close(fbdev_fd);
        fbdev_fd = -1;
    }

    for (int i = 0; i < 2; i++)
    {
        if (nwm_to_app[i] >= 0)
            close(nwm_to_app[i]);

        if (app_to_nwm[i] >= 0)
            close(app_to_nwm[i]);
    }
}

bool Window::update()
{
#if defined(__NAVY__) && !defined(__ISA_NATIVE__)
    /* A successor can keep using the canvas and input pipe after fork.
     * Keep both alive until the last process in the window group exits. */
    if (leader_exited)
    {
        const int alive = navy_group_alive(child_pid);
        if (alive == 0)
            return false;

        if (alive < 0)
            perror("nwm: group status");
    }
#else
    int status;

    if (child_pid > 0 && waitpid(child_pid, &status, WNOHANG) == child_pid)
    {
        child_status = status;
        printf("nwm: child %d exited with status %d\n", (int)child_pid, status);
        return false;
    }
#endif

    if (read_fd != -1)
    {
        do
        {
            char buf[64];
            int nread = read(read_fd, buf, sizeof(buf) - 1); // this a non-blocking read

            if (nread == 0)
            {
                /* Clients close their control pipe after the canvas handshake. */
                close(read_fd);
                app_to_nwm[0] = read_fd = -1;
                break;
            }

            if (nread < 0)
            {
                break;
            }

            buf[nread] = '\0';
            int w, h;
            char option[8] = {}, feature[8] = {};
            int ret = sscanf(buf, "%d %d %7s %7s", &w, &h, option, feature);
            mouse_events = ret >= 3 && !strcmp(option, "mouse");
            cursor_events = mouse_events && ret == 4 && !strcmp(feature, "cursor");

            if (ret < 2 || !resize(w, h))
            {
                /* EOF releases a client whose canvas request cannot be served. */
                mouse_events = cursor_events = false;
                close(write_fd);
                nwm_to_app[1] = write_fd = -1;
                close(read_fd);
                app_to_nwm[0] = read_fd = -1;
                break;
            }
        } while (1);
    }

    if (fb != nullptr && canvas != nullptr)
    {
        /* The canvas holds our last copy of the shared client pixels.
         * Only publish the changed span of each row. The title border
         * offsets the destination by one pixel, so use 32-bit accesses
         * rather than newlib's unaligned byte-by-byte memcpy on RV64. */
        for (int row = 0; row < fh; ++row)
        {
            const uint32_t *src = fb + row * fw;
            uint32_t *dst = canvas + (dy + row) * w + dx;
            int first = 0;

            while (first < fw && src[first] == dst[first])
            {
                ++first;
            }

            if (first == fw)
            {
                continue;
            }

            int end = fw;

            while (end > first + 1 && src[end - 1] == dst[end - 1])
            {
                --end;
            }

            for (int i = first; i < end; ++i)
            {
                dst[i] = src[i];
            }

            wm->mark_rect(x + dx + first, y + dy + row, end - first, 1);
        }
    }

    return true;
}
