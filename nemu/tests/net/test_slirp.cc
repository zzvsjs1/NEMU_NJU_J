#include <libslirp.h>
#include <unistd.h>
#include "bus.h"

// Supply the libslirp side of the API to control timing and callback order.
// The separate bare-metal ARP test links to the real library.
struct Slirp
{
    const SlirpCb *cb;
    void *opaque;
};

static Slirp stack;
static bool cleaned;
static int channel[2];
static int slot;
static int expected_events;
static int polls;
static int inputs;
static int forwards;

int slirp_add_hostfwd(Slirp *s, int udp, in_addr host, int host_port, in_addr guest, int guest_port)
{
    assert(s == &stack && host.s_addr == htonl(INADDR_LOOPBACK) && guest.s_addr == htonl(0x0a00020f));
    assert(udp == forwards && host_port == (udp ? 5353 : 8080) && guest_port == (udp ? 53 : 80));
    ++forwards;
    return 0;
}

Slirp *slirp_new(const SlirpConfig *cfg, const SlirpCb *cb, void *opaque)
{
    if (getenv("TEST_SLIRP_FAIL"))
    {
        return nullptr;
    }

    assert(cfg->in_enabled && !cfg->in6_enabled && !cfg->enable_emu);
    assert(cfg->disable_host_loopback == (getenv("TEST_ALLOW_HOST") == nullptr));
    assert(cfg->vnetwork.s_addr == htonl(0x0a000200) && cfg->vnetmask.s_addr == htonl(0xffffff00));
    assert(cfg->vhost.s_addr == htonl(0x0a000202) && cfg->vnameserver.s_addr == htonl(0x0a000203));
    assert(cfg->vdhcp_start.s_addr == htonl(0x0a00020f));

#if SLIRP_CONFIG_VERSION_MAX >= 6
    assert(cfg->version == 6 && cb->register_poll_socket && cb->unregister_poll_socket);
#else
    assert(cfg->version == 4 && cb->register_poll_fd && cb->unregister_poll_fd);
#endif

    stack = {cb, opaque};
    return &stack;
}

void slirp_cleanup(Slirp *s)
{
    assert(s == &stack && !cleaned);
    cleaned = true;
}

static void check_cleanup()
{
    assert(cleaned);
}

#if SLIRP_CONFIG_VERSION_MAX >= 6
void slirp_pollfds_fill_socket(Slirp *s, uint32_t *timeout, SlirpAddPollSocketCb add, void *opaque)
#else
void slirp_pollfds_fill(Slirp *s, uint32_t *timeout, SlirpAddPollCb add, void *opaque)
#endif
{
    assert(s == &stack && *timeout == 0);
    slot = add(channel[0], SLIRP_POLL_IN, opaque);
    assert(slot >= 0);
}

void slirp_pollfds_poll(Slirp *s, int error, SlirpGetREventsCb events, void *opaque)
{
    assert(s == &stack && !error);
    assert(events(slot, opaque) == expected_events);
    ++polls;
}

static void inject(size_t len, uint8_t tag)
{
    uint8_t bytes[capacity + 1] = {tag};
    stack.cb->send_packet(bytes, len, stack.opaque);
}

void slirp_input(Slirp *s, const uint8_t *frame, int len)
{
    assert(s == &stack && len == 14);
    inject(61, 0x55);

    // A synchronous reply must not overwrite the input while libslirp owns it.
    for (int i = 0; i < len; ++i)
    {
        assert(frame[i] == i);
    }

    ++inputs;
}

static void check_buffers()
{
    assert(load(present) && !load(rx_len) && load(tx_len) == capacity);
    inject(13, 0x11);
    inject(capacity + 1, 0x22);
    assert(!load(rx_len));

    // Interleave delivery of a full RX frame with guest writes to TX.
    for (unsigned i = 0; i < 14; ++i)
    {
        if (i == 7)
        {
            inject(capacity, 0x33);
        }

        store<uint8_t>(tx + i, i);
    }

    store(submit, 14u);
    assert(inputs == 1 && load(rx_len) == capacity && load<uint8_t>(rx) == 0x33);
    assert(load(tx_len) == capacity);
    store(ack, 1u);

    // A synchronous reply must survive behind the earlier frame.
    assert(load(rx_len) == 61 && load<uint8_t>(rx) == 0x55);
    store(ack, 1u);

    store(submit, 14u);
    assert(inputs == 2 && load(rx_len) == 61 && load<uint8_t>(rx) == 0x55);
    store(ack, 1u);
    assert(!load(rx_len));

    // A single host poll can emit several segments, then a FIN. Keep the
    // oldest eight frames in order and drop overflow without disturbing RX.
    for (unsigned i = 0; i < 10; ++i)
    {
        inject(100 + i, i + 1);
    }

    for (unsigned i = 0; i < 8; ++i)
    {
        assert(load(rx_len) == 100 + i && load<uint8_t>(rx) == i + 1);
        store(ack, 1u);
    }

    assert(!load(rx_len));
}

static void *timer;
static int fired;

static void on_timer(void *opaque)
{
    assert(opaque == &fired);

    // Rearm for the next tick, then cancel from inside the callback.
    if (++fired == 1)
    {
        stack.cb->timer_mod(timer, stack.cb->clock_get_ns(stack.opaque) / 1000000, stack.opaque);
    }
    else
    {
        stack.cb->timer_free(timer, stack.opaque);
    }
}

static void check_update()
{
    assert(pipe(channel) == 0);
    const SlirpCb *cb = stack.cb;

    timer = cb->timer_new(on_timer, &fired, stack.opaque);
    const int64_t now_ms = cb->clock_get_ns(stack.opaque) / 1000000;
    cb->timer_mod(timer, now_ms + 60000, stack.opaque);

    // An empty pipe must not stall the emulator.
    net_update();
    assert(polls == 1 && !fired);

    assert(write(channel[1], "x", 1) == 1);
    expected_events = SLIRP_POLL_IN;
    cb->timer_mod(timer, now_ms, stack.opaque);
    net_update();
    assert(polls == 2 && fired == 1);

    char byte;
    assert(read(channel[0], &byte, 1) == 1);
    assert(close(channel[1]) == 0);
    expected_events = SLIRP_POLL_HUP;

    // The first tick runs the rearmed timer. The second must skip it.
    net_update();
    net_update();
    assert(polls == 4 && fired == 2);
    assert(close(channel[0]) == 0);
}

int main()
{
    if (!getenv("TEST_SLIRP_FAIL"))
    {
        // Register before init_net constructs the gateway. Exit handlers run
        // in reverse order, so the gateway destructor must have run first.
        assert(atexit(check_cleanup) == 0);
    }

    init_net();
    assert(forwards == (getenv("TEST_FORWARD") ? 2 : 0));
    check_buffers();
    check_update();
}
