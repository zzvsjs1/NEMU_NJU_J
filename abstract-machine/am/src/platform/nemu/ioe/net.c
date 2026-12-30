#include <am.h>
#include <nemu.h>

/*
 * Register offsets are byte offsets on every ISA. Use MMIO directly because
 * the x86 in/out helpers address I/O ports. Control accesses must be 32 bits,
 * while the two frame windows support only single-byte accesses.
 */
#define NET_REG(offset) (*(volatile uint32_t *)(uintptr_t)(NEMU_NET_ADDR + (offset)))

static volatile uint8_t *const tx_window = (volatile uint8_t *)(uintptr_t)(NEMU_NET_ADDR + NEMU_NET_TX_BUF);
static const volatile uint8_t *const rx_window = (const volatile uint8_t *)(uintptr_t)(NEMU_NET_ADDR + NEMU_NET_RX_BUF);

void __am_net_config(AM_NET_CONFIG_T *cfg)
{
    cfg->present = NET_REG(NEMU_NET_PRESENT) != 0;
}

void __am_net_mac(AM_NET_MAC_T *mac)
{
    const uint32_t words[] = {NET_REG(NEMU_NET_MAC_LOW), NET_REG(NEMU_NET_MAC_HIGH)};
    for (unsigned i = 0; i < sizeof(mac->addr); ++i)
    {
        mac->addr[i] = (uint8_t)(words[i / 4] >> (8 * (i % 4)));
    }
}

void __am_net_status(AM_NET_STATUS_T *status)
{
    status->rx_len = NET_REG(NEMU_NET_RX_LEN);
    status->tx_len = NET_REG(NEMU_NET_TX_LEN);
}

static size_t area_size(Area buf)
{
    // A reversed range or a length truncated to 32 bits could appear to fit the device.
    const uintptr_t start = (uintptr_t)buf.start;
    const uintptr_t end = (uintptr_t)buf.end;

    if (start == 0 || end <= start)
    {
        return 0;
    }

    return end - start;
}

void __am_net_tx(AM_NET_TX_T *tx)
{
    const size_t length = area_size(tx->buf);

    if (length < NEMU_NET_MIN_FRAME || length > NEMU_NET_CAPACITY || length > NET_REG(NEMU_NET_TX_LEN))
    {
        return;
    }

    const uint8_t *source = tx->buf.start;

    for (size_t i = 0; i < length; ++i)
    {
        tx_window[i] = source[i];
    }

    // The submit write lets the device consume the whole frame immediately.
    NET_REG(NEMU_NET_TX_SUBMIT) = (uint32_t)length;
}

void __am_net_rx(AM_NET_RX_T *rx)
{
    const uint32_t length = NET_REG(NEMU_NET_RX_LEN);

    // Leave the frame queued if the caller cannot receive it in full.
    if (length < NEMU_NET_MIN_FRAME || length > NEMU_NET_CAPACITY || length > area_size(rx->buf))
    {
        return;
    }

    uint8_t *destination = rx->buf.start;

    for (uint32_t i = 0; i < length; ++i)
    {
        destination[i] = rx_window[i];
    }

    // Acknowledging advances the window to the next frame.
    NET_REG(NEMU_NET_RX_ACK) = 1;
}
