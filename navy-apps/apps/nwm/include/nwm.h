#ifndef __NWM_H__
#define __NWM_H__

#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <sys/types.h>
#include <BDF.h>

class Window;
class WindowManager;

#define FOREACH_EVENT(_) \
    _("t", timer) \
    _("ku", keyup) \
    _("kd", keydown) \
    _("m", mouse) \
    _("A-GRAVE", switch_window) \
    _("A-UP", moveup_window) \
    _("A-DOWN", movedown_window) \
    _("A-LEFT", moveleft_window) \
    _("A-RIGHT", moveright_window) \
    _("A-R", appfinder)

class Window
{
  public:
    static constexpr unsigned key_capacity = 128;
    using KeyName = char[20];

  protected:
    void draw_raw_px(int x, int y, uint32_t color);
    void draw_raw_ch(BDF_Font *font, int x, int y, char ch, uint32_t color);

    WindowManager *wm;
    int app_to_nwm[2], nwm_to_app[2]; // file descriptors connecting the window's children
    size_t fb_bytes = 0;

    /* A slow client can drain its pending releases after focus has moved. */
    KeyName pending_keys[key_capacity];
    unsigned pending_head = 0, pending_count = 0;

  public:
    static const int border_px = 1;
    static const int title_px = 16;
    static const uint32_t border_col = 0xc4c4c4;
    static const uint32_t title_col = 0x353535;

    char title[64]; // titlebar
    bool has_titlebar;
    bool has_alpha;

    int x, y, w, h;     // upper-left position (x, y) and window size (w * h)
    int fw, fh, dx, dy; // frame buffer size (fw * fh) and offset (dx, dy)

    int read_fd, write_fd; // IPC file descriptors. read_fd must be non-blocking
    int fbdev_fd;
    pid_t child_pid;
    int child_status;
    bool leader_exited = false;
    bool smoke_canvas_seen;
    bool mouse_events = false;
    bool cursor_events = false;
    bool leave_pending = false;

    uint32_t *canvas;
    uint32_t *fb; // directly drawn by children

    Window(WindowManager *wm, const char *cmd, const char *const *argv, const char **envp);
    ~Window();

    void move(int x, int y);
    void center();
    bool resize(int w, int h);

    void draw_px(int x, int y, uint32_t color);
    void draw_ch(BDF_Font *font, int x, int y, char ch, uint32_t color);
    void draw();

    bool update();
    bool press_key(const KeyName &name);
    void release_key(const KeyName &name);
    void flush_releases();
};

class BgImage;
class WindowSwitcher;
class AppFinder;

class WindowManager
{
  private:
    uint32_t *fb;
    bool *changed;
    uint32_t uptime;
    BgImage *background;
    WindowSwitcher *switcher;
    AppFinder *appfinder;
    bool display_switcher, display_appfinder;
    bool mouse_inside = false, mouse_captured = false;
    int client_buttons = 0;
    bool ctrl = false, alt = false;

    /* The physical keyboard belongs to NWM. A held key must stay
     * suppressed across window switches until its real release. */
    struct Key
    {
        Window::KeyName name;
        bool suppressed;
    };

    Key held_keys[Window::key_capacity];
    unsigned key_count = 0;
    unsigned find_key(const char *name) const;
    void release_keys();

    void set_focus(Window *);
    void leave_client();
    void update_cursor();
    void draw_window(Window *win);
    void validate_smoke_canvases();
    void launch_selected_app();

  public:
    int w, h, tw, th;
    BDF_Font *font, *title_font;
    Window *focus, *windows[16];
    bool smoke_test, smoke_failed;
    int smoke_validated, smoke_exited;

    WindowManager(int width, int height);
    ~WindowManager();
    Window *spawn(const char *path, const char **argv);
    void handle_event(const char *evt);
    void render();
    void mark_dirty(int x, int y);
    void mark_rect(int x, int y, int width, int height);
#define DECLARE_HANDLER(n, h) void evt_##h(const char *);
    FOREACH_EVENT(DECLARE_HANDLER)
#undef DECLARE_HANDLER
};

#include <winimpl.h>

#endif
