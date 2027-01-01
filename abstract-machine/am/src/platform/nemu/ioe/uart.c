#include <am.h>
#include <nemu.h>

/** @brief Report the console even when the emulator has disabled host input. */
void __am_uart_config(AM_UART_CONFIG_T *cfg)
{
    cfg->present = true;
}

/** @brief Send one byte through the legacy port without requiring IOE initialisation. */
void putch(char ch)
{
    outb(SERIAL_PORT + NEMU_UART_DATA, ch);
}

/** @brief Route an IOE transmit request through the same byte port as early console output. */
void __am_uart_tx(AM_UART_TX_T *tx)
{
    putch(tx->data);
}

/**
 * @brief Read the data port once without waiting for input.
 * @pre Check AM_UART_STATUS.readable first to distinguish a received 0xff from an empty port.
 */
void __am_uart_rx(AM_UART_RX_T *rx)
{
    rx->data = (char)inb(SERIAL_PORT + NEMU_UART_DATA);
}

/** @brief Sample all receive flags in a single non-consuming line-status read. */
void __am_uart_status(AM_UART_STATUS_T *status)
{
    uint8_t flags = inb(SERIAL_PORT + NEMU_UART_LSR);
    status->readable = (flags & NEMU_UART_RX_READY) != 0;
    status->eof = (flags & NEMU_UART_RX_EOF) != 0;
    status->error = (flags & NEMU_UART_RX_ERROR) != 0;
}

/**
 * @brief Submit console output directly to NEMU before or after IOE initialisation.
 * @return The accepted prefix. A short bulk write ends the call so the
 *         caller can resume at the first unsent byte without duplicating output.
 */
size_t putbuf(const void *data, size_t size)
{
    const char *bytes = data;
    size_t written = 0;

#ifndef __ISA_MIPS32__
    // Both endpoints must fit in the 32-bit bulk address window. Test the
    // last byte by subtraction so the range check itself cannot wrap.
    const uintptr_t source = (uintptr_t)data;
    if (size && source <= UINT32_MAX && size - 1 <= UINT32_MAX - source)
    {
        while (written < size)
        {
            size_t count = size - written;
            if (count > NEMU_UART_MAX_WRITE)
                count = NEMU_UART_MAX_WRITE;

            // The device reads the buffer during the TX_SIZE store. Keep
            // the compiler from moving buffer initialisation past submission.
            asm volatile("" : : : "memory");
            outl(SERIAL_PORT + NEMU_UART_TX_SRC, (uint32_t)(source + written));
            outl(SERIAL_PORT + NEMU_UART_TX_SIZE, count);
            const uint32_t accepted = inl(SERIAL_PORT + NEMU_UART_TX_SIZE);
            if (accepted > count)
                break;

            written += accepted;
            if (accepted < count)
                break;
        }
        return written;
    }
#endif

    // MIPS needs CPU loads for software TLB refills. The byte port also
    // handles buffers that the bulk address register cannot represent.
    while (written < size)
        putch(bytes[written++]);

    return written;
}
