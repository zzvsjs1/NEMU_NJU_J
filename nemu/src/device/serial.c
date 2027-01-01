#include <device/map.h>
#include <utils.h>
#include "guest-read.h"

#define NEMU_PLATFORM_CONSTANTS_ONLY
#include "../../../abstract-machine/am/src/platform/nemu/include/nemu.h"
#undef NEMU_PLATFORM_CONSTANTS_ONLY

#ifndef CONFIG_TARGET_AM
#include "../monitor/sdb/sdb.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static uint8_t *serial_base;
// Only DATA reads advance next. Repeated status probes see the same prefix.
static uint8_t input[4096];
static size_t next, end;
// EOF also represents a disabled receiver. Zero allows another refill.
static uint8_t rx_state = NEMU_UART_RX_EOF;

#ifndef CONFIG_TARGET_AM
static int input_fd = -1;

/**
 * @brief Select a receive stream for the lifetime of the emulator.
 *
 * An unset NEMU_SERIAL_INPUT uses the build default. An empty value or
 * "off" disables input. Only batch runs can use "stdin" because interactive
 * SDB reads its commands there. Any other value must name an existing FIFO.
 */
static void open_input(void)
{
    const char *source = getenv("NEMU_SERIAL_INPUT");
#ifdef CONFIG_SERIAL_INPUT_FIFO
    if (!source)
        source = "/tmp/nemu.serial";
#endif
    if (!source || !*source || !strcmp(source, "off"))
        return;

    if (!strcmp(source, "stdin"))
    {
        if (!sdb_is_batch_mode())
        {
            fprintf(stderr, "NEMU_SERIAL_INPUT=stdin requires batch mode (-b) to avoid sharing input with SDB\n");
            exit(EXIT_FAILURE);
        }
        input_fd = STDIN_FILENO;
    }
    else
    {
        // Keep a writer open so a sender can reconnect without exposing
        // permanent EOF to the guest when the last external writer closes.
        input_fd = open(source, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        if (input_fd < 0)
        {
            fprintf(stderr, "serial: cannot open input FIFO '%s': %s\n", source, strerror(errno));
            exit(EXIT_FAILURE);
        }

        struct stat st;
        if (fstat(input_fd, &st) < 0 || !S_ISFIFO(st.st_mode))
        {
            fprintf(stderr, "serial: expected a named pipe at '%s'\n", source);
            exit(EXIT_FAILURE);
        }
    }
    rx_state = 0;
}

/**
 * @brief Probe an empty receive buffer once from the CPU thread.
 *
 * Polling leaves the shell's stdin flags and terminal settings intact.
 * Transient interruptions allow a later probe. EOF and hard errors persist.
 */
static void refill(void)
{
    if (next != end || rx_state)
        return;

    struct pollfd fd = {.fd = input_fd, .events = POLLIN};
    int ready = poll(&fd, 1, 0);
    if (ready == 0 || (ready < 0 && errno == EINTR))
        return;

    if (ready < 0 || !(fd.revents & (POLLIN | POLLHUP)))
    {
        rx_state = NEMU_UART_RX_ERROR;
        return;
    }

    // A hangup can accompany unread pipe data. Only a zero-byte read
    // confirms that the guest has drained the stream.
    const ssize_t bytes = read(input_fd, input, sizeof(input));
    if (bytes > 0)
    {
        next = 0;
        end = (size_t)bytes;
    }
    else if (bytes == 0)
        rx_state = NEMU_UART_RX_EOF;
    else if (errno != EAGAIN && errno != EINTR)
        rx_state = NEMU_UART_RX_ERROR;
}
#endif

/**
 * @brief Forward a binary span to the AM console or host standard error.
 * @return Bytes accepted before completion or the first unrecoverable write.
 */
static size_t transmit(const uint8_t *bytes, size_t length)
{
#ifdef CONFIG_TARGET_AM
    return putbuf(bytes, length);
#else
    // Bypass stdio so prompts without a newline reach the host immediately
    // while emulator diagnostics retain their usual buffering.
    size_t done = 0;
    while (done < length)
    {
        const ssize_t n = write(STDERR_FILENO, bytes + done, length - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;

        done += (size_t)n;
    }
    return done;
#endif
}

/**
 * @brief Send a bounded UART request using the issuing CPU's address space.
 * @param source First guest virtual address in the 32-bit register window.
 * @param size Requested byte count for this submission.
 * @return Length of the accepted prefix, including progress before a failed
 *         translation or short host write. An invalid range returns zero.
 */
static uint32_t transmit_guest(uint32_t source, uint32_t size)
{
    if (size == 0 || size > NEMU_UART_MAX_WRITE || size - 1 > UINT32_MAX - source)
        return 0;

    uint32_t done = 0;
    while (done < size)
    {
        uint8_t *host;
        size_t chunk;
        if (!device_guest_read_chunk(source + done, size - done, &host, &chunk))
            break;

        size_t sent = transmit(host, chunk);
        done += sent;
        if (sent < chunk)
            break;
    }
    return done;
}

/**
 * @brief Serve byte-wide UART accesses and the synchronous bulk transmit registers.
 * @param offset Byte offset within the mapped register bank.
 * @param len Access width in bytes.
 * @param is_write True after a guest store, false before a guest load.
 */
static void serial_io_handler(uint32_t offset, int len, bool is_write)
{
    if (offset == NEMU_UART_DATA && len == 1 && is_write)
    {
        transmit(serial_base, 1);
        return;
    }

    if ((offset == NEMU_UART_DATA || offset == NEMU_UART_LSR) && len == 1 && !is_write)
    {
#ifndef CONFIG_TARGET_AM
        refill();
#endif
        if (offset == NEMU_UART_LSR)
            serial_base[offset] = NEMU_UART_TX_EMPTY | rx_state | (next < end ? NEMU_UART_RX_READY : 0);
        else
            serial_base[offset] = next < end ? input[next++] : 0xff;
        return;
    }

    if ((offset == NEMU_UART_TX_SRC || offset == NEMU_UART_TX_SIZE) && len == 4)
    {
        if (offset == NEMU_UART_TX_SIZE && is_write)
        {
            // TX_SRC only stages the address. A TX_SIZE store commits the
            // request and replaces its length with the count for readback.
            uint32_t *regs = (uint32_t *)serial_base;
            regs[NEMU_UART_TX_SIZE / 4] = transmit_guest(regs[NEMU_UART_TX_SRC / 4], regs[NEMU_UART_TX_SIZE / 4]);
        }
        return;
    }

    panic("unsupported UART access at offset %u, width %d", offset, len);
}

/** @brief Attach the UART register bank to the configured port or memory bus. */
void init_serial(void)
{
#ifndef CONFIG_TARGET_AM
    open_input();
#endif
    serial_base = new_space(NEMU_UART_REG_BYTES);
    memset(serial_base, 0, NEMU_UART_REG_BYTES);
#ifdef CONFIG_HAS_PORT_IO
    add_pio_map("serial", CONFIG_SERIAL_PORT, serial_base, NEMU_UART_REG_BYTES, serial_io_handler);
#else
    add_mmio_map("serial", CONFIG_SERIAL_MMIO, serial_base, NEMU_UART_REG_BYTES, serial_io_handler);
#endif
}
