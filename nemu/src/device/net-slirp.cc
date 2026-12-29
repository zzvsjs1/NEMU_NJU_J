#include "net-slirp.h"
#include <libslirp.h>
#include <poll.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <list>
#include <vector>

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include "../../../abstract-machine/am/src/platform/nemu/include/nemu.h"
#undef NEMU_PLATFORM_CONSTANTS_ONLY

namespace net_slirp
{
namespace
{
constexpr int64_t disarmed_deadline = -1;

struct Timer
{
    SlirpTimerCb fire;
    void *arg;
    int64_t deadline_ms;
};

struct Gateway
{
    Slirp *handle = nullptr;
    SlirpCb callbacks = {};
    Receive receive = nullptr;
    std::list<Timer> timers;
    std::vector<pollfd> fds;

    ~Gateway()
    {
        // libslirp can release timers and unregister sockets during cleanup.
        // Keep the callback table and its backing containers alive until then.
        if (handle)
        {
            slirp_cleanup(handle);
        }
    }
};

Gateway &gateway()
{
    static Gateway instance;
    return instance;
}

ssize_t send_packet(const void *data, size_t length, void *opaque)
{
    auto &gw = *static_cast<Gateway *>(opaque);
    gw.receive(static_cast<const uint8_t *>(data), length);

    // The NIC consumes the whole frame even when it drops it on overflow.
    return static_cast<ssize_t>(length);
}

void guest_error(const char *message, void *)
{
    std::fprintf(stderr, "libslirp: %s\n", message);
}

int64_t clock_ns(void *)
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

void *new_timer(SlirpTimerCb fire, void *arg, void *opaque)
{
    auto &timers = static_cast<Gateway *>(opaque)->timers;

    // libslirp keeps the list node's address as its timer handle. Inserting
    // at the front also defers timers created during a walk to the next tick.
    timers.push_front({fire, arg, disarmed_deadline});
    return &timers.front();
}

void modify_timer(void *timer, int64_t deadline_ms, void *)
{
    static_cast<Timer *>(timer)->deadline_ms = deadline_ms;
}

void free_timer(void *timer, void *)
{
    // A callback may free itself or a neighbour. Defer erasure to the walk
    // so the iterator in run_timers() stays valid across each callback.
    static_cast<Timer *>(timer)->fire = nullptr;
}

void run_timers(Gateway &gw)
{
    // libslirp supplies absolute millisecond deadlines on its nanosecond clock.
    const int64_t now_ms = clock_ns(nullptr) / 1000000;

    for (auto it = gw.timers.begin(); it != gw.timers.end();)
    {
        if (!it->fire)
        {
            it = gw.timers.erase(it);
            continue;
        }

        if (it->deadline_ms >= 0 && it->deadline_ms <= now_ms)
        {
            // Disarm first so a callback can rearm its own timer.
            it->deadline_ms = disarmed_deadline;
            it->fire(it->arg);
        }

        ++it;
    }
}

// NEMU polls without blocking and rebuilds the descriptor set on each tick.
// libslirp therefore has no sleeping thread to wake or persistent watch to edit.
void notify(void *)
{
}

#if SLIRP_CONFIG_VERSION_MAX >= 6
void poll_registration_changed(slirp_os_socket, void *)
#else
void poll_registration_changed(int, void *)
#endif
{
}

int add_fd(int fd, int events, void *opaque)
{
    auto &fds = static_cast<Gateway *>(opaque)->fds;
    short mask = 0;

    if (events & SLIRP_POLL_IN)
    {
        mask |= POLLIN;
    }

    if (events & SLIRP_POLL_OUT)
    {
        mask |= POLLOUT;
    }

    if (events & SLIRP_POLL_PRI)
    {
        mask |= POLLPRI;
    }

    // poll reports ERR and HUP independently of the requested mask.
    // libslirp retains an index, so growing the vector cannot break a lookup.
    fds.push_back({fd, mask, 0});
    return static_cast<int>(fds.size() - 1);
}

int get_events(int index, void *opaque)
{
    const short events = static_cast<Gateway *>(opaque)->fds[index].revents;
    int mask = 0;

    if (events & POLLIN)
    {
        mask |= SLIRP_POLL_IN;
    }

    if (events & POLLOUT)
    {
        mask |= SLIRP_POLL_OUT;
    }

    if (events & POLLPRI)
    {
        mask |= SLIRP_POLL_PRI;
    }

    if (events & (POLLERR | POLLNVAL))
    {
        mask |= SLIRP_POLL_ERR;
    }

    if (events & POLLHUP)
    {
        mask |= SLIRP_POLL_HUP;
    }

    return mask;
}
} // namespace

bool init(Receive receive, bool allow_host_loopback)
{
    auto &gw = gateway();
    gw.receive = receive;

    auto &cb = gw.callbacks;
    cb.send_packet = send_packet;
    cb.guest_error = guest_error;
    cb.clock_get_ns = clock_ns;
    cb.timer_new = new_timer;
    cb.timer_mod = modify_timer;
    cb.timer_free = free_timer;
    cb.notify = notify;

    SlirpConfig cfg = {};

#if SLIRP_CONFIG_VERSION_MAX >= 6
    // libslirp 4.9 introduced the socket API with configuration version 6.
    cfg.version = 6;
    cb.register_poll_socket = poll_registration_changed;
    cb.unregister_poll_socket = poll_registration_changed;
#else
    cfg.version = 4;
    cb.register_poll_fd = poll_registration_changed;
    cb.unregister_poll_fd = poll_registration_changed;
#endif

    cfg.in_enabled = true;
    cfg.vnetwork.s_addr = htonl(NEMU_NET_NETWORK);
    cfg.vnetmask.s_addr = htonl(0xffffff00u);
    cfg.vhost.s_addr = htonl(NEMU_NET_GATEWAY);
    cfg.vnameserver.s_addr = htonl(NEMU_NET_DNS);
    cfg.vdhcp_start.s_addr = htonl(NEMU_NET_GUEST_IP);
    cfg.disable_host_loopback = !allow_host_loopback;

    gw.handle = slirp_new(&cfg, &cb, &gw);
    return gw.handle != nullptr;
}

void input(const uint8_t *frame, int length)
{
    slirp_input(gateway().handle, frame, length);
}

void update()
{
    auto &gw = gateway();
    run_timers(gw);

    gw.fds.clear();
    uint32_t timeout = 0;

#if SLIRP_CONFIG_VERSION_MAX >= 6
    slirp_pollfds_fill_socket(gw.handle, &timeout, add_fd, &gw);
#else
    slirp_pollfds_fill(gw.handle, &timeout, add_fd, &gw);
#endif

    // A blocking poll here would also stop the guest CPU and its timers.
    const int ready = gw.fds.empty() ? 0 : poll(gw.fds.data(), gw.fds.size(), 0);

    if (ready < 0 && errno != EINTR)
    {
        std::perror("libslirp poll");
    }

    // Even an empty poll advances libslirp's internal TCP/IP timers.
    slirp_pollfds_poll(gw.handle, ready < 0, get_events, &gw);
}
} // namespace net_slirp
