#pragma once

extern "C"
{
#include <device/map.h>

    void init_net(void);
    void net_update(void);
}

// Pin the guest-visible layout independently of the implementation.
constexpr unsigned present = 0x00;
constexpr unsigned rx_len = 0x04;
constexpr unsigned tx_len = 0x08;
constexpr unsigned submit = 0x0c;
constexpr unsigned ack = 0x10;
constexpr unsigned mac_low = 0x14;
constexpr unsigned mac_high = 0x18;
constexpr unsigned tx = 0x400;
constexpr unsigned rx = 0xa00;
constexpr unsigned capacity = 1536;

static uint8_t page[4096];
static io_callback_t callback;

static_assert(tx + capacity == rx && rx + capacity == sizeof(page));

uint8_t *new_space(int size)
{
    assert(size == sizeof(page));
    memset(page, 0xcc, sizeof(page));
    return page;
}

void add_mmio_map(const char *, paddr_t addr, void *space, uint32_t size, io_callback_t handler)
{
    assert(addr == 0xa0001000u && size == sizeof(page) && space == page);
    assert(!callback && handler);
    callback = handler;
}

// Reproduce map.c's ordering. The callback prepares bytes before a load and
// consumes bytes after a store, including illegal writes to status registers.
template <typename T = uint32_t> static T load(unsigned offset)
{
    T value;
    callback(offset, sizeof(T), false);
    memcpy(&value, page + offset, sizeof(T));
    return value;
}

template <typename T = uint32_t> static void store(unsigned offset, T value)
{
    memcpy(page + offset, &value, sizeof(T));
    callback(offset, sizeof(T), true);
}
