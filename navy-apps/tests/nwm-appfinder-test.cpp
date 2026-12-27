#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Only filesystem calls are replaced; the real AppFinder handles selection. */
static int appfinder_open(const char *path, int flags, ...);
static int appfinder_fstat(int fd, struct stat *status);
static int appfinder_close(int fd);

#define open appfinder_open
#define fstat appfinder_fstat
#define close appfinder_close
#include <nwm.h>
#undef open
#undef fstat
#undef close

static constexpr int catalogue_size = sizeof(default_apps) / sizeof(default_apps[0]);
static const char *installed_paths[catalogue_size];
static bool directory_entry[catalogue_size];
static bool open_entries[catalogue_size];
static int installed_count;
static int outstanding_descriptors;
static size_t icon_text_length;
static int previous_y;
static char icon_text[32];

static int appfinder_open(const char *path, int flags, ...)
{
    assert((flags & O_ACCMODE) == O_RDONLY);

    for (int i = 0; i < installed_count; i++)
    {
        if (strcmp(path, installed_paths[i]) == 0)
        {
            assert(!open_entries[i]);
            open_entries[i] = true;
            outstanding_descriptors++;
            return i + 10;
        }
    }

    errno = ENOENT;
    return -1;
}

static int appfinder_fstat(int fd, struct stat *status)
{
    const int index = fd - 10;
    assert(index >= 0 && index < installed_count && open_entries[index]);
    memset(status, 0, sizeof(*status));
    status->st_mode = directory_entry[index] ? S_IFDIR : S_IFREG;
    return 0;
}

static int appfinder_close(int fd)
{
    const int index = fd - 10;
    assert(index >= 0 && index < installed_count && open_entries[index]);
    open_entries[index] = false;
    outstanding_descriptors--;
    return 0;
}

/* Drawing stubs keep this test independent of SDL, child processes and fonts. */
BDF_Font::BDF_Font(const char *) : w(7), h(13) {}
BDF_Font::~BDF_Font() {}

WindowManager::WindowManager(int width, int height) : w(width), h(height)
{
    font = new BDF_Font(nullptr);
}

WindowManager::~WindowManager()
{
    delete font;
}

Window::Window(WindowManager *manager, const char *, const char *const *, const char **)
{
    wm = manager;
    x = y = w = h = 0;
    canvas = nullptr;
}

Window::~Window() {}

bool Window::resize(int width, int height)
{
    assert(width > 0 && height > 0);
    w = width;
    h = height;
    return true;
}

void Window::move(int new_x, int new_y)
{
    x = new_x;
    y = new_y;
}

void Window::draw_px(int, int, uint32_t) {}

void Window::draw_ch(BDF_Font *font, int x, int y, char ch, uint32_t)
{
    assert(x >= 0 && x + font->w <= w && y >= 0 && y + font->h <= h);

    if (icon_text_length + 2 < sizeof(icon_text))
    {
        if (icon_text_length && y != previous_y)
            icon_text[icon_text_length++] = '\n';

        icon_text[icon_text_length++] = ch;
        previous_y = y;
    }
}

static void reset_catalogue()
{
    assert(outstanding_descriptors == 0);
    installed_count = 0;
    icon_text_length = 0;
    memset(icon_text, 0, sizeof(icon_text));
    memset(directory_entry, 0, sizeof(directory_entry));
}

static void test_default_image(WindowManager &manager)
{
    reset_catalogue();
    installed_paths[installed_count++] = "/bin/nterm";
    AppFinder finder(&manager);
    assert(outstanding_descriptors == 0);
    assert(strcmp(icon_text, "Term\ninal") == 0);
    assert(strcmp(finder.getcmd(), "/bin/nterm") == 0);
    assert(strcmp(finder.getargv()[0], "/bin/nterm") == 0);

    finder.next();
    finder.prev();
    assert(strcmp(finder.getcmd(), "/bin/nterm") == 0);

    /* Screen coordinates inside the first item activate it; padding does not. */
    assert(finder.select_at(finder.x + 6, finder.y + 6));
    assert(finder.select_at(finder.x + 43, finder.y + 43));
    assert(!finder.select_at(finder.x + 5, finder.y + 6));
    assert(!finder.select_at(finder.x + 44, finder.y + 6));
    assert(!finder.select_at(finder.x + 6, finder.y + 5));
    assert(!finder.select_at(finder.x + 6, finder.y + 44));
    assert(!finder.select_at(-1, -1));
}

static void test_sparse_catalogue(WindowManager &manager)
{
    reset_catalogue();
    installed_paths[installed_count++] = "/bin/nterm";
    installed_paths[installed_count++] = "/bin/nslider";
    installed_paths[installed_count++] = "/bin/pal";
    directory_entry[1] = true;

    AppFinder finder(&manager);
    assert(outstanding_descriptors == 0);
    finder.next();
    assert(strcmp(finder.getcmd(), "/bin/pal") == 0);
    assert(strcmp(finder.getargv()[0], "/bin/pal") == 0);
    finder.next();
    assert(strcmp(finder.getcmd(), "/bin/nterm") == 0);
    finder.prev();
    assert(strcmp(finder.getcmd(), "/bin/pal") == 0);

    assert(finder.select_at(finder.x + 6, finder.y + 6));
    assert(strcmp(finder.getcmd(), "/bin/nterm") == 0);
    assert(!finder.select_at(finder.x + 46, finder.y + 6));
    assert(strcmp(finder.getcmd(), "/bin/nterm") == 0);
    assert(finder.select_at(finder.x + 50, finder.y + 6));
    assert(strcmp(finder.getcmd(), "/bin/pal") == 0);
    assert(!finder.select_at(finder.x + 94, finder.y + 6));
}

static void test_empty_catalogue(WindowManager &manager)
{
    reset_catalogue();
    AppFinder finder(&manager);
    assert(outstanding_descriptors == 0);
    assert(icon_text_length > 0);
    assert(finder.getcmd() == nullptr);
    assert(finder.getargv() == nullptr);
    finder.next();
    finder.prev();
    assert(finder.getcmd() == nullptr);
    assert(!finder.select_at(finder.x + 6, finder.y + 6));
}

static void test_music_player(WindowManager &manager)
{
    reset_catalogue();
    installed_paths[installed_count++] = "/bin/NavyMusicPlayer";

    AppFinder finder(&manager);
    assert(outstanding_descriptors == 0);
    assert(strcmp(icon_text, "Navy\nMusic\nPlayer") == 0);
    assert(finder.select_at(finder.x + 6, finder.y + 6));
    assert(strcmp(finder.getcmd(), "/bin/NavyMusicPlayer") == 0);
    assert(strcmp(finder.getargv()[0], "/bin/NavyMusicPlayer") == 0 && !finder.getargv()[1]);
}

int main()
{
    WindowManager manager(800, 600);
    test_default_image(manager);
    test_sparse_catalogue(manager);
    test_music_player(manager);
    test_empty_catalogue(manager);
    puts("nwm_appfinder test passed");
    return 0;
}
