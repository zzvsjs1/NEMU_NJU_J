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
static uint8_t input[4096];
static size_t next, end;
static uint8_t rx_state = NEMU_UART_RX_EOF;

#ifndef CONFIG_TARGET_AM
static int input_fd = -1;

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
        /* The operator owns the FIFO. Keep a writer open so a sender can
         * disconnect and reconnect without causing a permanent guest EOF. */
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

/* Only the CPU thread reads this stream. Poll before reading stdin to leave
 * the calling shell's file flags and terminal line discipline untouched. */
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

static size_t transmit(const uint8_t *bytes, size_t length)
{
#ifdef CONFIG_TARGET_AM
    return putbuf(bytes, length);
#else
    /* A submission is visible even without a newline. Do not change the
     * buffering of emulator diagnostics or wait for the next device tick. */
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
            uint32_t *regs = (uint32_t *)serial_base;
            regs[NEMU_UART_TX_SIZE / 4] = transmit_guest(regs[NEMU_UART_TX_SRC / 4], regs[NEMU_UART_TX_SIZE / 4]);
        }
        return;
    }

    panic("unsupported UART access at offset %u, width %d", offset, len);
}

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
