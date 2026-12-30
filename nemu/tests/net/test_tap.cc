#include "../../src/device/net-tap.h"
#include <fcntl.h>
#include <net/if.h>
#include <linux/if_tun.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <cstdlib>
#include <cstring>

// Linker wrappers keep the unit test independent of host privileges and
// exercise queue saturation, interrupted calls and device removal on demand.
constexpr int control_fd = 101;
constexpr int tap_fd = 102;
constexpr size_t capacity = 1536;
static bool control_open;
static bool tap_open;
static bool up;
static bool attached;
static bool persistent;
static int write_error;
static bool short_write;
static bool detached;
static unsigned reads;
static unsigned writes;
static unsigned received;

extern "C" int __wrap_socket(int domain, int type, int protocol)
{
    assert(domain == AF_INET && type == (SOCK_DGRAM | SOCK_CLOEXEC) && protocol == 0);
    assert(!control_open);
    control_open = true;
    return control_fd;
}

extern "C" int __wrap_open(const char *path, int flags, ...)
{
    assert(!tap_open && up && std::strcmp(path, "/dev/net/tun") == 0);
    assert((flags & (O_ACCMODE | O_NONBLOCK | O_CLOEXEC)) == (O_RDWR | O_NONBLOCK | O_CLOEXEC));
    tap_open = true;
    return tap_fd;
}

extern "C" int __wrap_close(int fd)
{
    assert(fd == tap_fd || fd == control_fd);
    bool &open = fd == tap_fd ? tap_open : control_open;
    assert(open);
    open = false;
    return 0;
}

extern "C" int __wrap_ioctl(int fd, unsigned long operation, ...)
{
    va_list args;
    va_start(args, operation);
    auto *request = va_arg(args, struct ifreq *);
    va_end(args);

    if (operation == SIOCGIFFLAGS)
    {
        assert(control_open && fd == control_fd);
        if (std::strcmp(request->ifr_name, "missing") == 0)
        {
            errno = ENODEV;
            return -1;
        }

        assert(std::strcmp(request->ifr_name, "tap0") == 0);
        request->ifr_flags = up ? IFF_UP : 0;
        return 0;
    }

    assert(tap_open && fd == tap_fd);
    if (operation == TUNSETIFF)
    {
        assert(std::strcmp(request->ifr_name, "tap0") == 0);
        assert(request->ifr_flags == (IFF_TAP | IFF_NO_PI));
        if (!attached)
        {
            errno = EBUSY;
            return -1;
        }

        return 0;
    }

    assert(operation == TUNGETIFF);
    request->ifr_flags = IFF_TAP | IFF_NO_PI | (persistent ? IFF_PERSIST : 0);
    return 0;
}

extern "C" ssize_t __wrap_write(int fd, const void *data, size_t size)
{
    assert(tap_open && fd == tap_fd && size == capacity);
    const auto *bytes = static_cast<const uint8_t *>(data);
    assert(bytes[0] == 0x42 && bytes[size - 1] == 0x24);

    ++writes;
    if (write_error)
    {
        errno = write_error;
        return -1;
    }

    return short_write ? size - 1 : size;
}

extern "C" ssize_t __wrap_read(int fd, void *data, size_t size)
{
    assert(tap_open && fd == tap_fd && size > capacity);
    if (detached)
    {
        errno = EBADFD;
        return -1;
    }

    ++reads;
    if (reads == 1 || reads > 13)
    {
        errno = reads == 1 ? EINTR : EAGAIN;
        return -1;
    }

    std::memset(data, reads, size);
    // Neither a runt nor a truncated jumbo frame is a valid RX packet.
    if (reads == 2)
    {
        return 13;
    }

    return reads == 3 ? size : capacity;
}

static void receive(const uint8_t *bytes, size_t size)
{
    assert(size == capacity && bytes[0] == received + 4 && bytes[size - 1] == bytes[0]);
    ++received;
}

static void check_cleanup()
{
    assert(!control_open && !tap_open);
}

static void check_failure(bool transmit)
{
    const pid_t child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        if (transmit)
        {
            short_write = true;
            uint8_t frame[capacity] = {0x42};
            frame[capacity - 1] = 0x24;
            net_tap::input(frame, sizeof(frame));
        }
        else
        {
            detached = true;
            net_tap::update(receive);
        }

        _exit(EXIT_SUCCESS);
    }

    int result;
    assert(waitpid(child, &result, 0) == child);
    assert(WIFEXITED(result) && WEXITSTATUS(result) == EXIT_FAILURE);
}

int main()
{
    assert(std::atexit(check_cleanup) == 0);
    assert(!net_tap::init(nullptr));
    assert(!net_tap::init(""));
    assert(!net_tap::init("tap%d"));
    assert(!net_tap::init("0123456789abcdef"));
    assert(!net_tap::init("missing"));
    assert(!net_tap::init("tap0"));
    up = true;
    assert(!net_tap::init("tap0"));
    attached = true;
    assert(!net_tap::init("tap0"));
    check_cleanup();
    persistent = true;
    assert(net_tap::init("tap0") && net_tap::writable());
    assert(!net_tap::init("tap0") && net_tap::writable());

    uint8_t frame[capacity] = {0x42};
    frame[capacity - 1] = 0x24;
    write_error = EAGAIN;
    net_tap::input(frame, sizeof(frame));
    assert(writes == 1 && !net_tap::writable());
    std::memset(frame, 0, sizeof(frame));

    // A blocked writer must own its bytes and leave room for inbound traffic.
    write_error = EINTR;
    net_tap::update(receive);
    assert(writes == 2 && !net_tap::writable() && received > 0 && received < 10);
    write_error = 0;
    net_tap::update(receive);
    assert(writes == 3 && net_tap::writable() && received == 10);
    net_tap::update(receive);
    assert(writes == 3 && received == 10);
    check_failure(true);
    check_failure(false);
}
