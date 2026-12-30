#include "net-tap.h"
#include <fcntl.h>
#include <net/if.h>
#include <linux/if_tun.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include "../../../abstract-machine/am/src/platform/nemu/include/nemu.h"
#undef NEMU_PLATFORM_CONSTANTS_ONLY

namespace net_tap
{
namespace
{
struct Tap
{
    int fd = -1;
    uint8_t pending[NEMU_NET_CAPACITY];
    size_t length = 0;

    ~Tap()
    {
        if (fd >= 0)
        {
            close(fd);
        }
    }
};

Tap &tap()
{
    static Tap instance;
    return instance;
}

bool interface_up(ifreq &request)
{
    // TUNSETIFF can create a missing interface for a privileged caller.
    // Require an already configured port before attempting to attach.
    const int control = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (control < 0)
    {
        std::perror("NEMU_NET=tap: socket");
        return false;
    }

    const int result = ioctl(control, SIOCGIFFLAGS, &request);
    const int error = errno;
    close(control);

    if (result < 0)
    {
        std::fprintf(stderr, "NEMU_NET=tap: cannot inspect %s: %s\n", request.ifr_name, std::strerror(error));
        if (error == ENODEV)
        {
            std::fprintf(stderr, "From the repository root, run 'make -C nemu net-list' to choose a dedicated Ethernet port, "
                                 "then use 'make -C nemu net-up PORT' with the matching NEMU_TAP name.\n");
        }

        return false;
    }

    if (!(request.ifr_flags & IFF_UP))
    {
        std::fprintf(stderr, "NEMU_NET=tap: %s is down, bring it up before starting NEMU\n", request.ifr_name);
        return false;
    }

    return true;
}

bool transmit(int fd, const uint8_t *frame, size_t length)
{
    const ssize_t count = write(fd, frame, length);
    if (count == static_cast<ssize_t>(length))
    {
        return true;
    }

    if (count < 0)
    {
        // Defer interrupted calls too, so even a signal storm cannot stall
        // the guest CPU inside the MMIO handler.
        if (errno == EAGAIN || errno == EINTR || errno == ENOBUFS)
        {
            return false;
        }

        std::perror("NEMU_NET=tap: write");
    }
    else
    {
        // Each write is one Ethernet frame. Sending the suffix separately
        // would put an unrelated, malformed packet on the LAN.
        std::fprintf(stderr, "NEMU_NET=tap: short write (%zd of %zu bytes)\n", count, length);
    }

    std::exit(EXIT_FAILURE);
}
} // namespace

bool init(const char *name)
{
    auto &port = tap();
    if (port.fd >= 0)
    {
        std::fprintf(stderr, "NEMU_NET=tap: a TAP interface is already attached\n");
        return false;
    }

    // Reject aliases and kernel name templates as well as truncation.
    if (!name || !*name || std::strlen(name) >= IFNAMSIZ || std::strpbrk(name, "%/: \t\r\n\v\f"))
    {
        std::fprintf(stderr, "NEMU_NET=tap requires NEMU_TAP to name an existing TAP interface\n");
        return false;
    }

    ifreq request = {};
    std::memcpy(request.ifr_name, name, std::strlen(name) + 1);
    if (!interface_up(request))
    {
        return false;
    }

    const int fd = open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
    {
        std::perror("NEMU_NET=tap: open /dev/net/tun");
        return false;
    }

    request.ifr_flags = IFF_TAP | IFF_NO_PI;
    if (ioctl(fd, TUNSETIFF, &request) < 0 || ioctl(fd, TUNGETIFF, &request) < 0)
    {
        std::fprintf(stderr, "NEMU_NET=tap: cannot attach to %s: %s\n", name, std::strerror(errno));
        close(fd);
        return false;
    }

    // If the port disappeared after the initial lookup, closing a newly
    // created non-persistent device removes it. Accept raw Ethernet only.
    constexpr int required = IFF_TAP | IFF_NO_PI | IFF_PERSIST;
    if ((request.ifr_flags & (required | IFF_VNET_HDR)) != required)
    {
        std::fprintf(stderr, "NEMU_NET=tap: %s must be a persistent TAP without packet or virtio headers\n", name);
        close(fd);
        return false;
    }

    port.fd = fd;
    return true;
}

bool writable()
{
    const auto &port = tap();
    return port.fd >= 0 && port.length == 0;
}

void input(const uint8_t *frame, size_t length)
{
    assert(writable() && frame && length >= NEMU_NET_MIN_FRAME && length <= NEMU_NET_CAPACITY);
    auto &port = tap();
    if (!transmit(port.fd, frame, length))
    {
        // The NIC can reuse its staging buffer after this call. Advertise
        // no TX space until update() has sent this entire private copy.
        std::memcpy(port.pending, frame, length);
        port.length = length;
    }
}

void update(void (*receive)(const uint8_t *, size_t))
{
    auto &port = tap();
    if (port.length && transmit(port.fd, port.pending, port.length))
    {
        port.length = 0;
    }

    // TAP truncates an oversized packet to the read buffer. One spare byte
    // distinguishes that case from a valid maximum-sized Ethernet frame.
    uint8_t frame[NEMU_NET_CAPACITY + 1];
    for (unsigned budget = 8; budget > 0; --budget)
    {
        const ssize_t count = read(port.fd, frame, sizeof(frame));
        if (count < 0)
        {
            if (errno == EAGAIN)
            {
                break;
            }

            if (errno == EINTR)
            {
                continue;
            }

            std::perror("NEMU_NET=tap: read");
            std::exit(EXIT_FAILURE);
        }

        if (count == 0)
        {
            std::fprintf(stderr, "NEMU_NET=tap: unexpected end of input\n");
            std::exit(EXIT_FAILURE);
        }

        if (count >= NEMU_NET_MIN_FRAME && count <= NEMU_NET_CAPACITY)
        {
            receive(frame, static_cast<size_t>(count));
        }
    }
}
} // namespace net_tap
