#include "bus.h"

static void check_status(bool enabled, uint32_t pending)
{
    assert(load(present) == enabled);
    assert(load(rx_len) == pending);
    assert(load(tx_len) == (enabled && !pending ? capacity : 0));
    assert(load(mac_low) == (enabled ? 0x00000002u : 0));
    assert(load(mac_high) == (enabled ? 0x0f02u : 0));
}

static void check_frame(unsigned length)
{
    const auto frame_byte = [length](unsigned i)
    {
        // A change of length makes stale bytes from an earlier frame visible.
        return static_cast<uint8_t>(i + length);
    };

    for (unsigned i = 0; i < length; ++i)
    {
        store<uint8_t>(tx + i, frame_byte(i));
    }

    // Only byte accesses are valid in the two data windows.
    store<uint16_t>(tx, 0xdead);
    store(submit, length);
    check_status(true, length);
    assert(load<uint16_t>(rx) == 0);

    // The pending frame must survive another submission and writes to RX.
    store<uint8_t>(tx, 0xff);
    store(submit, 42u);
    store<uint8_t>(rx + length - 1, frame_byte(length - 1) ^ 0xff);
    store(rx_len, UINT32_MAX);
    store(tx_len, capacity);

    // Only an aligned word containing 1 can consume a frame.
    store<uint8_t>(ack, 1);
    store<uint16_t>(ack, 1);
    store<uint64_t>(ack, 1);
    store(ack + 1, 1u);
    store(ack, 2u);
    check_status(true, length);

    for (unsigned i = 0; i < length; ++i)
    {
        assert(load<uint8_t>(rx + i) == frame_byte(i));
    }

    if (length < capacity)
    {
        assert(load<uint8_t>(rx + length) == 0);
    }

    store(ack, 1u);
    check_status(true, 0);
    assert(load<uint8_t>(rx) == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const bool enabled = strcmp(argv[1], "loopback") == 0;

    init_net();
    assert(callback);
    check_status(enabled, 0);

    // A write to the backing page must not change the reported capabilities.
    store(present, enabled ? 0u : 1u);
    store(rx_len, 42u);
    store(tx_len, UINT32_MAX);
    store(ack, 1u);
    check_status(enabled, 0);

    if (!enabled)
    {
        store(submit, 61u);
        check_status(false, 0);
        return 0;
    }

    // These stores overlap TX_SUBMIT but have the wrong width or alignment.
    store<uint8_t>(submit, 61);
    store<uint16_t>(submit, 61);
    store<uint64_t>(tx_len, uint64_t{61} << 32);
    store(submit + 1, 61u);

    store(submit, 0u);
    store(submit, 13u);
    store(submit, capacity + 1);
    store(submit, UINT32_MAX);
    check_status(true, 0);

    check_frame(14);
    check_frame(capacity);
    check_frame(61);
    return 0;
}
