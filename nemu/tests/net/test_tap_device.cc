#include "bus.h"
#include "../../src/device/net-tap.h"

// Exercise the MMIO boundary independently of a Linux network namespace.
static uint8_t mac[6];
static bool blocked;
static unsigned sent;

namespace net_tap
{
bool init(const char *name)
{
    return name && strcmp(name, "tap0") == 0;
}

bool writable()
{
    return !blocked;
}

void input(const uint8_t *frame, size_t length)
{
    assert(length == 14 && memcmp(frame + 6, mac, sizeof(mac)) == 0);
    assert(frame[0] == 0xff && frame[13] == 0x06);
    blocked = true;
    ++sent;
}

void update(void (*receive)(const uint8_t *, size_t))
{
    blocked = false;
    uint8_t frame[14] = {};
    memcpy(frame, mac, sizeof(mac));
    frame[5] ^= 1;
    receive(frame, sizeof(frame)); // Unicast for a different station.
    frame[5] ^= 1;
    receive(frame, sizeof(frame));
    memset(frame, 0xff, sizeof(mac));
    receive(frame, sizeof(frame));
}
} // namespace net_tap

int main()
{
    init_net();
    assert(load(present) == 1);
    const uint32_t low = load(mac_low);
    const uint32_t high = load(mac_high);
    assert(high <= 0xffff && (low & 3) == 2);

    if (getenv("NEMU_NET_MAC"))
    {
        assert(low == 0x3c2b1a02 && high == 0x5e4d);
    }

    store(mac_low, ~low);
    store(mac_high, ~high);
    assert(load(mac_low) == low && load(mac_high) == high);

    for (unsigned i = 0; i < sizeof(mac); ++i)
    {
        mac[i] = (i < 4 ? low : high) >> ((i % 4) * 8);
        store<uint8_t>(tx + i, 0xff);
        store<uint8_t>(tx + 6 + i, mac[i]);
    }

    store<uint8_t>(tx + 13, 0x06);
    store(submit, 14u);
    assert(sent == 1 && load(tx_len) == 0 && load(rx_len) == 0);
    store(submit, 14u);
    assert(sent == 1);
    net_update();
    assert(load(tx_len) == capacity && load(rx_len) == 14);

    for (unsigned i = 0; i < sizeof(mac); ++i)
    {
        assert(load<uint8_t>(rx + i) == mac[i]);
    }

    store(ack, 1u);
    assert(load(rx_len) == 14 && load<uint8_t>(rx) == 0xff);
    store(ack, 1u);
    assert(load(rx_len) == 0);
}
