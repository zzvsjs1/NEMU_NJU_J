#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <unistd.h>
#include <dlfcn.h>
#include <assert.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <SDL2/SDL.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include "../include/sys/audio.h"
#include "../include/sys/framebuffer.h"
#include "host_cursor.h"

#define MODE_800x600

#define FPS 60
#define WINDOW_W 800
#define WINDOW_H 600
#ifdef MODE_800x600
const int disp_w = WINDOW_W, disp_h = WINDOW_H;
#else
const int disp_w = 400, disp_h = 300;
#endif
static constexpr off_t framebuffer_size = disp_w * disp_h * sizeof(uint32_t);
#define RMASK 0x00ff0000
#define GMASK 0x0000ff00
#define BMASK 0x000000ff
#define AMASK 0x00000000

static FILE *(*glibc_fopen)(const char *path, const char *mode) = NULL;
static int (*glibc_open)(const char *path, int flags, ...) = NULL;
static ssize_t (*glibc_read)(int fd, void *buf, size_t count) = NULL;
static ssize_t (*glibc_write)(int fd, const void *buf, size_t count) = NULL;
static off_t (*glibc_lseek)(int fd, off_t offset, int whence) = NULL;
static int (*glibc_execve)(const char *filename, char *const argv[], char *const envp[]) = NULL;

static SDL_Window *window = NULL;
static SDL_Surface *surface = NULL;
static SDL_AudioDeviceID audio_device;
static char fsimg_path[512] = "";

static bool use_dummy_video()
{
    const char *driver = getenv("SDL_VIDEODRIVER");
    return driver != NULL && strcmp(driver, "dummy") == 0;
}

static inline void get_fsimg_path(char *newpath, const char *path)
{
    sprintf(newpath, "%s%s", fsimg_path, path);
}

#define _KEYS(_) \
    _(ESCAPE) \
    _(F1) \
    _(F2) \
    _(F3) \
    _(F4) \
    _(F5) \
    _(F6) \
    _(F7) \
    _(F8) \
    _(F9) \
    _(F10) \
    _(F11) \
    _(F12) \
    _(GRAVE) \
    _(1) \
    _(2) \
    _(3) \
    _(4) \
    _(5) \
    _(6) \
    _(7) \
    _(8) \
    _(9) \
    _(0) \
    _(MINUS) \
    _(EQUALS) \
    _(BACKSPACE) \
    _(TAB) \
    _(Q) \
    _(W) \
    _(E) \
    _(R) \
    _(T) \
    _(Y) \
    _(U) \
    _(I) \
    _(O) \
    _(P) \
    _(LEFTBRACKET) \
    _(RIGHTBRACKET) \
    _(BACKSLASH) \
    _(CAPSLOCK) \
    _(A) \
    _(S) \
    _(D) \
    _(F) \
    _(G) \
    _(H) \
    _(J) \
    _(K) \
    _(L) \
    _(SEMICOLON) \
    _(APOSTROPHE) \
    _(RETURN) \
    _(LSHIFT) \
    _(Z) \
    _(X) \
    _(C) \
    _(V) \
    _(B) \
    _(N) \
    _(M) \
    _(COMMA) \
    _(PERIOD) \
    _(SLASH) \
    _(RSHIFT) \
    _(LCTRL) \
    _(APPLICATION) \
    _(LALT) \
    _(SPACE) \
    _(RALT) \
    _(RCTRL) \
    _(UP) \
    _(DOWN) \
    _(LEFT) \
    _(RIGHT) \
    _(INSERT) \
    _(DELETE) \
    _(HOME) \
    _(END) \
    _(PAGEUP) \
    _(PAGEDOWN)

#define COND(k) \
    if (scancode == SDL_SCANCODE_##k) \
        name = #k;

/* Keep a private descriptor for device identity. User descriptors can be
 * closed, reused or duplicated without changing the underlying device. */
struct DeviceHandle
{
    int fd = -1;
    struct stat identity;

    void init(int source)
    {
        fd = source;
        int result = fstat(fd, &identity);
        assert(result == 0);
    }

    bool can_open(int flags, int access_mode) const
    {
        if (fd < 0)
        {
            errno = ENODEV;
            return false;
        }

        if (flags & O_DIRECTORY)
        {
            errno = ENOTDIR;
            return false;
        }

        if ((flags & O_ACCMODE) != access_mode)
        {
            errno = access_mode == O_RDWR ? EINVAL : EACCES;
            return false;
        }

        return true;
    }

    int open(int flags, int access_mode = O_RDONLY) const
    {
        if (!can_open(flags, access_mode))
            return -1;

        return fcntl(fd, (flags & O_CLOEXEC) ? F_DUPFD_CLOEXEC : F_DUPFD, 0);
    }

    bool owns(const struct stat &info) const
    {
        return fd >= 0 && info.st_dev == identity.st_dev && info.st_ino == identity.st_ino;
    }
};

/* Fixed-size writes fit within PIPE_BUF. Independent pipes let an application
 * read either input without consuming records from the other device. */
static constexpr size_t input_record_size = 64;
struct InputDevice
{
    DeviceHandle reader;
    int writer;

    void init()
    {
        int fifo[2];
        int result = pipe2(fifo, O_NONBLOCK | O_CLOEXEC);
        assert(result == 0);
        reader.init(fifo[0]);
        writer = fifo[1];
    }

    void enqueue(const char *format, ...) const
    {
        char record[input_record_size] = {};
        va_list args;
        va_start(args, format);
        int n = vsnprintf(record, sizeof(record), format, args);
        va_end(args);
        assert(n > 0 && (size_t)n < sizeof(record));

        /* An unread device must never stall the other one. Linux pipes can
         * stay full until an entire page has been drained. Evict complete
         * records until the newest one fits, tolerating concurrent reads. */
        while (glibc_write(writer, record, sizeof(record)) < 0)
        {
            if (errno == EINTR)
                continue;

            if (errno != EAGAIN)
            {
                perror("native input write");
                abort();
            }

            char oldest[input_record_size];
            if (glibc_read(reader.fd, oldest, sizeof(oldest)) < 0 && errno != EAGAIN && errno != EINTR)
            {
                perror("native input discard");
                abort();
            }
        }
    }
};

static DeviceHandle framebuffer, audio, serial;
static int serial_output = -1;
static InputDevice keyboard, mouse;

static ssize_t read_input(int fd, void *buf, size_t count)
{
    if (count == 0)
        return 0;

    if (buf == NULL)
    {
        errno = EFAULT;
        return -1;
    }

    char record[input_record_size];
    ssize_t n = glibc_read(fd, record, sizeof(record));
    if (n < 0)
        return errno == EAGAIN ? 0 : -1;

    assert(n == sizeof(record));
    size_t length = strlen(record);
    if (length > count)
        length = count;

    memcpy(buf, record, length);
    return (ssize_t)length;
}

static int to_framebuffer(int coordinate, int window_size, int display_size)
{
    return SDL_clamp(coordinate, 0, window_size - 1) * display_size / window_size;
}

static int event_thread(void *args)
{
    SDL_Event event;
    int x = 0, y = 0;
    unsigned buttons = 0;

    /* Use the SDL2-specific entry point because the application may export
     * miniSDL's SDL_WaitEvent with a different event layout. */
    while (SDL_WaitEventTimeout(&event, -1))
    {
        switch (event.type)
        {
        case SDL_QUIT:
            exit(0);
            break;
        case SDL_KEYDOWN:
        case SDL_KEYUP:
        {
            const int scancode = event.key.keysym.scancode;
            const char *name = NULL;
            _KEYS(COND)

            if (name)
                keyboard.enqueue("k%c %s\n", event.type == SDL_KEYDOWN ? 'd' : 'u', name);
            break;
        }
        case SDL_MOUSEMOTION:
            x = to_framebuffer(event.motion.x, WINDOW_W, disp_w);
            y = to_framebuffer(event.motion.y, WINDOW_H, disp_h);
            buttons = event.motion.state & (SDL_BUTTON_LMASK | SDL_BUTTON_MMASK | SDL_BUTTON_RMASK);
            mouse.enqueue("mm %d %d %u\n", x, y, buttons);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
        {
            const char *name;
            switch (event.button.button)
            {
            case SDL_BUTTON_LEFT:
                name = "LEFT";
                break;
            case SDL_BUTTON_MIDDLE:
                name = "MIDDLE";
                break;
            case SDL_BUTTON_RIGHT:
                name = "RIGHT";
                break;
            default:
                continue;
            }

            x = to_framebuffer(event.button.x, WINDOW_W, disp_w);
            y = to_framebuffer(event.button.y, WINDOW_H, disp_h);
            const unsigned bit = SDL_BUTTON(event.button.button);
            const bool down = event.type == SDL_MOUSEBUTTONDOWN;
            buttons = down ? buttons | bit : buttons & ~bit;
            mouse.enqueue("m%c %s %d %d %u\n", down ? 'd' : 'u', name, x, y, buttons);
            break;
        }
        case SDL_MOUSEWHEEL:
            /* As on NEMU, wheel ticks reuse the last framebuffer position. */
            mouse.enqueue("mw %d %d %d %d %u\n", event.wheel.x, event.wheel.y, x, y, buttons);
            break;
        }
    }

    return 0;
}

static Uint32 texture_sync(Uint32 interval, void *param)
{
    SDL_BlitScaled(surface, NULL, SDL_GetWindowSurface(window), NULL);
    SDL_UpdateWindowSurface(window);
    return interval;
}

static int configure_audio(const void *arg)
{
    if (!arg)
    {
        errno = EFAULT;
        return -1;
    }

    AudioConfig cfg;
    memcpy(&cfg, arg, sizeof(cfg));
    if (!audio_config_valid(&cfg))
    {
        errno = EINVAL;
        return -1;
    }

    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
    {
        errno = EIO;
        return -1;
    }

    /* Reconfiguring NEMU discards the previous queue. Use SDL2's device API
     * here because the application can export miniSDL's SDL_OpenAudio. */
    if (audio_device)
        SDL_CloseAudioDevice(audio_device);

    SDL_AudioSpec spec = {};
    spec.freq = cfg.freq;
    spec.channels = cfg.channels;
    spec.samples = cfg.samples;
    spec.format = AUDIO_S16SYS;
    audio_device = SDL_OpenAudioDevice(NULL, 0, &spec, NULL, 0);
    if (!audio_device)
    {
        errno = EIO;
        return -1;
    }

    SDL_PauseAudioDevice(audio_device, 0);
    return 0;
}

static int32_t audio_free_bytes()
{
    const Uint32 used = audio_device ? SDL_GetQueuedAudioSize(audio_device) : 0;
    return used < NAVY_AUDIO_BUFSIZE ? NAVY_AUDIO_BUFSIZE - used : 0;
}

static ssize_t write_audio(const void *buf, size_t count)
{
    if (count == 0)
        return 0;

    if (!buf || !audio_device)
    {
        errno = !buf ? EFAULT : EINVAL;
        return -1;
    }

    /* SDL's queue is unbounded. Limit it to the guest buffer size and wait
     * for space only when a write exceeds the remaining capacity. */
    size_t written = 0;
    while (written < count)
    {
        size_t chunk = audio_free_bytes();
        if (chunk == 0)
        {
            if (SDL_GetAudioDeviceStatus(audio_device) == SDL_AUDIO_STOPPED)
                break;

            // Calling miniSDL's SDL_Delay here could re-enter the audio pump.
            usleep(1000);
            continue;
        }

        if (chunk > count - written)
            chunk = count - written;

        if (SDL_QueueAudio(audio_device, (const uint8_t *)buf + written, chunk) < 0)
            break;

        written += chunk;
    }

    if (written == 0)
    {
        errno = EIO;
        return -1;
    }

    return written;
}

static void open_display()
{
    int fd = memfd_create("framebuffer", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    assert(fd >= 0);
    int ret = ftruncate(fd, framebuffer_size);
    assert(ret == 0);
    // A client resizing the backing file could invalidate SDL's mapping.
    ret = fcntl(fd, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL);
    assert(ret == 0);
    framebuffer.init(fd);

    // Headless runs still expose the same device without opening a host window.
    if (use_dummy_video())
    {
        return;
    }

    void *pixels = mmap(NULL, framebuffer_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    assert(pixels != MAP_FAILED);
    SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_TIMER);
    window = SDL_CreateWindow("Simulated Nanos Application", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, WINDOW_W, WINDOW_H, 0);
    surface = SDL_CreateRGBSurfaceFrom(pixels, disp_w, disp_h, 32, disp_w * sizeof(uint32_t), RMASK, GMASK, BMASK, AMASK);
    SDL_Thread *thread = SDL_CreateThread(event_thread, "event thread", nullptr);
    assert(thread != NULL);
    SDL_DetachThread(thread);
    SDL_AddTimer(1000 / FPS, texture_sync, NULL);
}

static int open_write_only(const DeviceHandle &device, int flags)
{
    if (!device.can_open(flags, O_WRONLY))
        return -1;

    // Reopening gives each client its own offset and write-only access.
    // A dup would share both the offset and the private descriptor's mode.
    char path[40];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", device.fd);
    return glibc_open(path, O_WRONLY | (flags & O_CLOEXEC));
}

static ssize_t write_framebuffer(int fd, const void *buf, size_t count)
{
    if (count == 0)
        return 0;

    if (!buf)
    {
        errno = EFAULT;
        return -1;
    }

    const off_t offset = glibc_lseek(fd, 0, SEEK_CUR);
    if (offset < 0)
        return -1;

    if (offset > framebuffer_size || count > (size_t)(framebuffer_size - offset) ||
        offset % sizeof(uint32_t) != 0 || count % sizeof(uint32_t) != 0)
    {
        errno = EINVAL;
        return -1;
    }

    // As in Nanos-lite, only an explicit seek moves the device offset.
    return pwrite(fd, buf, count, offset);
}

static const char *redirect_path(char *newpath, const char *path)
{
    get_fsimg_path(newpath, path);

    if (0 == access(newpath, 0))
    {
        fprintf(stderr, "Redirecting file open: %s -> %s\n", path, newpath);
        return newpath;
    }

    return path;
}

extern "C" FILE *fopen(const char *path, const char *mode);
extern "C" int open(const char *path, int flags, ...);
extern "C" ssize_t read(int fd, void *buf, size_t count);
extern "C" ssize_t write(int fd, const void *buf, size_t count);
extern "C" int execve(const char *filename, char *const argv[], char *const envp[]);

FILE *fopen(const char *path, const char *mode)
{
    char newpath[512];

    if (glibc_fopen == NULL)
    {
        glibc_fopen = (FILE * (*)(const char *, const char *)) dlsym(RTLD_NEXT, "fopen");
        assert(glibc_fopen != NULL);
    }

    return glibc_fopen(redirect_path(newpath, path), mode);
}

int open(const char *path, int flags, ...)
{
    if (strcmp(path, "/dev/keyboard") == 0)
    {
        return keyboard.reader.open(flags);
    }
    else if (strcmp(path, "/dev/mouse") == 0)
    {
        return mouse.reader.open(flags);
    }
    else if (strcmp(path, "/dev/framebuffer") == 0)
    {
        return open_write_only(framebuffer, flags);
    }
    else if (strcmp(path, "/dev/serial") == 0)
    {
        return open_write_only(serial, flags);
    }
    else if (strcmp(path, "/dev/audio") == 0)
    {
        return audio.open(flags, O_RDWR);
    }
    else
    {
        char newpath[512];
        return glibc_open(redirect_path(newpath, path), flags);
    }
}

ssize_t read(int fd, void *buf, size_t count)
{
    struct stat info;
    if (fstat(fd, &info) < 0)
        return -1;

    if (keyboard.reader.owns(info) || mouse.reader.owns(info))
        return read_input(fd, buf, count);

    if (audio.owns(info))
    {
        if (count == 0)
            return 0;

        if (!buf)
        {
            errno = EFAULT;
            return -1;
        }

        const int32_t available = audio_free_bytes();
        if (count > sizeof(available))
            count = sizeof(available);

        memcpy(buf, &available, count);
        return count;
    }

    return glibc_read(fd, buf, count);
}

#ifdef __GLIBC__
/* With fortification, runtime flags or buffer lengths can select checked
 * symbols instead of open/read. Keep libc's checks for invalid calls. Valid
 * reads still need to strip the private padding from an input pipe record. */
extern "C" int __open_2(const char *path, int flags)
{
    if (__OPEN_NEEDS_MODE(flags))
    {
        auto checked_open = reinterpret_cast<decltype(&__open_2)>(dlsym(RTLD_NEXT, "__open_2"));
        return checked_open(path, flags);
    }

    return open(path, flags);
}

extern "C" ssize_t __read_chk(int fd, void *buf, size_t count, size_t capacity)
{
    if (count > capacity)
    {
        auto checked_read = reinterpret_cast<decltype(&__read_chk)>(dlsym(RTLD_NEXT, "__read_chk"));
        return checked_read(fd, buf, count, capacity);
    }

    return read(fd, buf, count);
}
#endif

ssize_t write(int fd, const void *buf, size_t count)
{
    struct stat info;
    if (fstat(fd, &info) < 0)
        return -1;

    if (audio.owns(info))
        return write_audio(buf, count);

    if (framebuffer.owns(info))
        return write_framebuffer(fd, buf, count);

    if (serial.owns(info))
        return glibc_write(serial_output, buf, count);

    return glibc_write(fd, buf, count);
}

off_t lseek(int fd, off_t offset, int whence) noexcept
{
    struct stat info;
    if (fstat(fd, &info) < 0)
        return -1;

    const bool is_framebuffer = framebuffer.owns(info);
    if (!is_framebuffer && !serial.owns(info))
        return glibc_lseek(fd, offset, whence);

    // Nanos-lite stream devices have no addressable bytes.
    const off_t size = is_framebuffer ? framebuffer_size : 0;
    off_t base;
    switch (whence)
    {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = glibc_lseek(fd, 0, SEEK_CUR);
        if (base < 0)
            return -1;
        break;
    case SEEK_END:
        base = size;
        break;
    default:
        errno = EINVAL;
        return -1;
    }

    // Check before addition to avoid overflow and leave failed seeks unchanged.
    if (offset < -base || offset > size - base)
    {
        errno = EINVAL;
        return -1;
    }

    return glibc_lseek(fd, base + offset, SEEK_SET);
}

/* At the Linux ABI boundary ioctl's third word can be an integer, a pointer
 * or unused. Pass that word through unchanged for host requests, including
 * legacy ones such as FIONREAD whose number does not encode an argument. */
extern "C" int native_ioctl(int fd, unsigned long request, uintptr_t arg) asm("ioctl");
int native_ioctl(int fd, unsigned long request, uintptr_t arg)
{
    struct stat info;
    if (fstat(fd, &info) < 0)
        return -1;

    if (serial.owns(info))
    {
        errno = ENOTTY;
        return -1;
    }

    if (framebuffer.owns(info))
    {
        if (request != FRAMEBUFFER_GET_INFO && request != FRAMEBUFFER_SET_CURSOR)
        {
            errno = ENOTTY;
            return -1;
        }

        if (!arg)
        {
            errno = EFAULT;
            return -1;
        }

        if (request == FRAMEBUFFER_SET_CURSOR)
        {
            uint32_t shape;
            memcpy(&shape, reinterpret_cast<const void *>(arg), sizeof(shape));

            if (shape >= FRAMEBUFFER_CURSOR_COUNT)
            {
                errno = EINVAL;
                return -1;
            }

            if (window)
            {
                host_set_cursor(shape);
            }

            return 0;
        }

        const FramebufferInfo dimensions = {.width = disp_w, .height = disp_h};
        memcpy(reinterpret_cast<void *>(arg), &dimensions, sizeof(dimensions));
        return 0;
    }

    if (!audio.owns(info))
    {
        static auto host_ioctl = reinterpret_cast<decltype(&ioctl)>(dlsym(RTLD_NEXT, "ioctl"));
        return host_ioctl(fd, request, arg);
    }

    if (request != AUDIO_SET_CONFIG)
    {
        errno = ENOTTY;
        return -1;
    }

    return configure_audio(reinterpret_cast<const void *>(arg));
}

int execve(const char *filename, char *const argv[], char *const envp[])
{
    char newpath[512];
    glibc_execve(redirect_path(newpath, filename), argv, envp);
    return -1;
}

struct Init
{
    Init()
    {
        glibc_fopen = (FILE * (*)(const char *, const char *)) dlsym(RTLD_NEXT, "fopen");
        assert(glibc_fopen != NULL);
        glibc_open = (int (*)(const char *, int, ...))dlsym(RTLD_NEXT, "open");
        assert(glibc_open != NULL);
        glibc_read = (ssize_t(*)(int fd, void *buf, size_t count))dlsym(RTLD_NEXT, "read");
        assert(glibc_read != NULL);
        glibc_write = (ssize_t(*)(int fd, const void *buf, size_t count))dlsym(RTLD_NEXT, "write");
        assert(glibc_write != NULL);
        glibc_lseek = reinterpret_cast<decltype(glibc_lseek)>(dlsym(RTLD_NEXT, "lseek"));
        assert(glibc_lseek != NULL);
        glibc_execve = (int (*)(const char *, char *const[], char *const[]))dlsym(RTLD_NEXT, "execve");
        assert(glibc_execve != NULL);

        // Keep the host console independent of application redirection. The
        // private memfd identifies serial descriptors without exposing host
        // terminal controls or allowing a seek to rewind redirected output.
        serial_output = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
        if (serial_output >= 0)
            serial.init(memfd_create("serial", MFD_CLOEXEC));

        keyboard.init();
        mouse.init();

        char *navyhome = getenv("NAVY_HOME");
        assert(navyhome);
        sprintf(fsimg_path, "%s/fsimg", navyhome);

        char newpath[512];
        get_fsimg_path(newpath, "/bin");
        setenv("PATH", newpath, 1); // overwrite the current PATH

        /*
         * Do not call host SDL_Init(0) here.  This shared object is preloaded into
         * Navy native apps that also define miniSDL's SDL_Init(), and the global
         * host initialisation can block under dummy/headless drivers before the app
         * reaches main().  Each simulated device below initialises the exact host
         * SDL subsystem it needs.
         */

        if (!getenv("NWM_APP"))
        {
            open_display();
        }

        audio.init(memfd_create("audio", MFD_CLOEXEC));
    }

    ~Init()
    {
        if (audio_device)
            SDL_CloseAudioDevice(audio_device);
    }
};

Init init;
