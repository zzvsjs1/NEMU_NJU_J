#include <am.h>
#include <stdio.h>
#include <poll.h>
#include <unistd.h>
#include <errno.h>
#include <termios.h>
#include <stdlib.h>

static struct termios orig_termios;
static AM_UART_STATUS_T pending;
static unsigned char byte;

void __am_uart_cleanup()
{
    tcsetattr(STDIN_FILENO, TCSANOW, &orig_termios);
}

void __am_uart_init()
{
    if (tcgetattr(STDIN_FILENO, &orig_termios) == 0)
    {
        struct termios raw = orig_termios;
        raw.c_lflag &= ~(ICANON | ECHO);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0)
            atexit(__am_uart_cleanup);
    }
}

void __am_uart_config(AM_UART_CONFIG_T *cfg)
{
    cfg->present = true;
}

void __am_uart_tx(AM_UART_TX_T *uart)
{
    putchar(uart->data);
}

void __am_uart_status(AM_UART_STATUS_T *status)
{
    /* poll reports regular files as readable even at EOF. Keep one byte
     * until RX consumes it, without changing the shell's file flags. */
    if (!pending.readable && !pending.eof && !pending.error)
    {
        struct pollfd fd = {.fd = STDIN_FILENO, .events = POLLIN};
        int ready = poll(&fd, 1, 0);
        if (ready > 0 && (fd.revents & (POLLIN | POLLHUP)))
        {
            ssize_t n = read(STDIN_FILENO, &byte, 1);
            pending.readable = n > 0;
            pending.eof = n == 0;
            pending.error = n < 0 && errno != EINTR && errno != EAGAIN;
        }
        else
            pending.error = ready > 0 || (ready < 0 && errno != EINTR);
    }

    *status = pending;
}

void __am_uart_rx(AM_UART_RX_T *uart)
{
    AM_UART_STATUS_T status;
    __am_uart_status(&status);
    uart->data = status.readable ? byte : -1;
    pending.readable = false;
}
