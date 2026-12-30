// AM's native <string.h> otherwise declares libc's C++ overloads alongside
// klib's C declarations for strchr and strrchr in NEMU's common.h.
#if defined(__ISA_NATIVE__) && !defined(__NATIVE_USE_KLIB__)
#define __NATIVE_USE_KLIB__
#endif

extern "C"
{
#include <device/map.h>
}

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include "../../../abstract-machine/am/src/platform/nemu/include/nemu.h"
#undef NEMU_PLATFORM_CONSTANTS_ONLY

#ifdef NEMU_HAS_SLIRP
#include "net-slirp.h"
#endif

#ifdef NEMU_HAS_TAP
#include "net-tap.h"
#include <sys/random.h>
#include <cerrno>
#include <charconv>
#endif

namespace
{
enum class Mode
{
    Off,
    Loopback,
    Slirp,
    Tap,
};

uint8_t *mmio_page;
Mode mode = Mode::Off;
uint8_t mac[6] = NEMU_NET_GUEST_MAC;

#ifdef NEMU_HAS_TAP
bool configure_mac(const char *text)
{
    if (!text)
    {
        // Reserve the local/unicast bits and leave 46 bits random so that
        // independent guests do not all claim the same DHCP lease.
        ssize_t count;
        do
        {
            count = getrandom(mac, sizeof(mac), 0);
        } while (count < 0 && errno == EINTR);

        if (count != sizeof(mac))
        {
            return false;
        }

        mac[0] = (mac[0] & 0xfc) | 2;
        return true;
    }

    if (strlen(text) != 17)
    {
        return false;
    }

    for (unsigned i = 0; i < sizeof(mac); ++i)
    {
        const char *pair = text + 3 * i;
        const auto result = std::from_chars(pair, pair + 2, mac[i], 16);
        if (result.ec != std::errc{} || result.ptr != pair + 2 || (i && pair[-1] != ':'))
        {
            return false;
        }
    }

    constexpr uint8_t zero[6] = {};
    return !(mac[0] & 1) && memcmp(mac, zero, sizeof(mac)) != 0;
}
#endif

/*
 * map_write updates the MMIO page before calling the device, even when a
 * guest writes to a read-only register. Keep the actual frame data private
 * and publish the requested bytes on each read.
 */
uint8_t tx_frame[NEMU_NET_CAPACITY];

struct Frame
{
    uint8_t data[NEMU_NET_CAPACITY];
    uint32_t length;
};

// A poll can deliver several TCP segments while the guest is staging TX.
// Keep the oldest frame visible until RX_ACK, even after a short read.
constexpr unsigned rx_depth = 8;
Frame rx_frames[rx_depth];
unsigned rx_head;
unsigned rx_count;

bool can_send()
{
#ifdef NEMU_HAS_TAP
    if (mode == Mode::Tap)
    {
        return net_tap::writable();
    }
#endif

    // Loopback promises that each submission can be read back immediately.
    return mode == Mode::Slirp || (mode == Mode::Loopback && rx_count == 0);
}

void receive_frame(const uint8_t *data, size_t length)
{
    // Drop a new arrival on overflow. The guest may be copying the head.
    if (rx_count == rx_depth || length < NEMU_NET_MIN_FRAME || length > NEMU_NET_CAPACITY)
    {
        return;
    }

    // A bridge can flood unknown unicast traffic. Deliver only this NIC's
    // unicast destination and group addresses (including broadcast).
    if (mode == Mode::Tap && !(data[0] & 1) && memcmp(data, mac, sizeof(mac)) != 0)
    {
        return;
    }

    Frame &frame = rx_frames[(rx_head + rx_count) % rx_depth];
    memcpy(frame.data, data, length);
    frame.length = length;
    ++rx_count;
}

void read_net(uint32_t offset, int len)
{
    const Frame &frame = rx_frames[rx_head];
    const uint32_t rx_len = rx_count == 0 ? 0 : frame.length;

    if (len == 1 && offset >= NEMU_NET_RX_BUF)
    {
        const uint32_t index = offset - NEMU_NET_RX_BUF;
        mmio_page[offset] = index < rx_len ? frame.data[index] : 0;
        return;
    }

    // Only 32-bit register reads and single-byte frame reads are valid.
    // Clear the whole access so stale writes cannot leak through the page.
    if (len != 4)
    {
        memset(mmio_page + offset, 0, len);
        return;
    }

    uint32_t value = 0;

    switch (offset)
    {
    case NEMU_NET_PRESENT:
        value = mode != Mode::Off;
        break;

    case NEMU_NET_RX_LEN:
        value = rx_len;
        break;

    case NEMU_NET_TX_LEN:
        value = can_send() ? NEMU_NET_CAPACITY : 0;
        break;

    case NEMU_NET_MAC_LOW:
    case NEMU_NET_MAC_HIGH:
        // Octets appear in Ethernet order, first octet in the low byte.
        if (mode != Mode::Off)
        {
            const unsigned start = offset == NEMU_NET_MAC_LOW ? 0 : 4;
            for (unsigned i = 0; i < 4 && start + i < sizeof(mac); ++i)
            {
                value |= uint32_t(mac[start + i]) << (8 * i);
            }
        }
        break;
    }

    memcpy(mmio_page + offset, &value, sizeof(value));
}

void net_io_handler(uint32_t offset, int len, bool is_write)
{
    if (!is_write)
    {
        read_net(offset, len);
        return;
    }

    if (mode == Mode::Off)
    {
        return;
    }

    if (len == 1 && offset >= NEMU_NET_TX_BUF && offset < NEMU_NET_RX_BUF && can_send())
    {
        tx_frame[offset - NEMU_NET_TX_BUF] = mmio_page[offset];
        return;
    }

    if (len != 4 || (offset != NEMU_NET_TX_SUBMIT && offset != NEMU_NET_RX_ACK))
    {
        return;
    }

    uint32_t value;
    memcpy(&value, mmio_page + offset, sizeof(value));

    if (offset == NEMU_NET_RX_ACK)
    {
        if (value == 1 && rx_count != 0)
        {
            rx_head = (rx_head + 1) % rx_depth;
            --rx_count;
        }

        return;
    }

    if (!can_send() || value < NEMU_NET_MIN_FRAME || value > NEMU_NET_CAPACITY)
    {
        return;
    }

#ifdef NEMU_HAS_SLIRP
    if (mode == Mode::Slirp)
    {
        net_slirp::input(tx_frame, value);
        return;
    }
#endif

#ifdef NEMU_HAS_TAP
    if (mode == Mode::Tap)
    {
        net_tap::input(tx_frame, value);
        return;
    }
#endif

    receive_frame(tx_frame, value);
}
} // namespace

extern "C" void net_update(void)
{
#ifdef NEMU_HAS_SLIRP
    if (mode == Mode::Slirp)
    {
        net_slirp::update();
    }
#endif
#ifdef NEMU_HAS_TAP
    if (mode == Mode::Tap)
    {
        net_tap::update(receive_frame);
    }
#endif
}

extern "C" void init_net(void)
{
#if !defined(CONFIG_TARGET_AM) && !defined(CONFIG_NET_PROBE_ONLY)
    const char *option = getenv("NEMU_NET");

#ifdef CONFIG_NET_DEFAULT
    // An explicitly empty NEMU_NET disables even a configured default.
    if (!option)
    {
        option = CONFIG_NET_DEFAULT;
    }
#endif

    if (option && strcmp(option, "loopback") == 0)
    {
        mode = Mode::Loopback;
    }
    else if (option && strcmp(option, "slirp") == 0)
    {
#ifdef NEMU_HAS_SLIRP
        const char *host_loopback = getenv("NEMU_NET_HOST_LOOPBACK");

        if (host_loopback && *host_loopback && strcmp(host_loopback, "0") != 0 && strcmp(host_loopback, "1") != 0)
        {
            fprintf(stderr, "Invalid NEMU_NET_HOST_LOOPBACK='%s', expected 0 or 1\n", host_loopback);
            exit(EXIT_FAILURE);
        }

        // The gateway exposes host loopback services only by explicit opt-in.
        const bool allow_host_loopback = host_loopback && strcmp(host_loopback, "1") == 0;

        const char *hostfwd = getenv("NEMU_NET_HOSTFWD");
#ifdef CONFIG_NET_HOSTFWD
        if (!hostfwd)
        {
            hostfwd = CONFIG_NET_HOSTFWD;
        }
#endif

        if (!net_slirp::init(receive_frame, allow_host_loopback, hostfwd))
        {
            exit(EXIT_FAILURE);
        }

        mode = Mode::Slirp;
#else
        fprintf(stderr, "NEMU_NET=slirp requires libslirp support. Install libslirp-dev and pkg-config, then rebuild NEMU.\n");
        exit(EXIT_FAILURE);
#endif
    }
    else if (option && strcmp(option, "tap") == 0)
    {
#ifdef NEMU_HAS_TAP
        const char *name = getenv("NEMU_TAP");
        const char *address = getenv("NEMU_NET_MAC");

#ifdef CONFIG_NET_DEFAULT_TAP
        if (!name)
        {
            name = CONFIG_NET_TAP;
        }

        if (!address && CONFIG_NET_MAC[0])
        {
            address = CONFIG_NET_MAC;
        }
#endif

        if (!configure_mac(address))
        {
            fprintf(stderr, "Set NEMU_NET_MAC to a nonzero unicast address such as 02:00:00:00:00:01\n");
            exit(EXIT_FAILURE);
        }

        if (!net_tap::init(name))
        {
            exit(EXIT_FAILURE);
        }

        mode = Mode::Tap;
        fprintf(stderr, "NEMU TAP %s MAC %02x:%02x:%02x:%02x:%02x:%02x\n", name, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
#else
        fprintf(stderr, "NEMU_NET=tap requires a native Linux build with TAP support\n");
        exit(EXIT_FAILURE);
#endif
    }
    else if (option && *option && strcmp(option, "off") != 0)
    {
        fprintf(stderr, "Invalid NEMU_NET='%s', expected off, loopback, slirp or tap\n", option);
        exit(EXIT_FAILURE);
    }
#endif

    // An absent device still needs a readable configuration register for AM.
    mmio_page = new_space(NEMU_NET_MMIO_SIZE);
    memset(mmio_page, 0, NEMU_NET_MMIO_SIZE);
    add_mmio_map("net", NEMU_NET_ADDR, mmio_page, NEMU_NET_MMIO_SIZE, net_io_handler);
}
