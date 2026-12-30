#ifndef NAVY_POLL_H
#define NAVY_POLL_H

#if defined(__ISA_NATIVE__) || (defined(__linux__) && !defined(__NAVY__) && !defined(__PLATFORM_NEMU))
#include_next <poll.h>
#else

#include <stdint.h>

#define POLLIN 0x001
#define POLLOUT 0x004
#define POLLERR 0x008
#define POLLHUP 0x010
#define POLLNVAL 0x020

typedef unsigned long nfds_t;

struct pollfd
{
    int32_t fd;
    int16_t events;
    int16_t revents;
};

#ifdef __cplusplus
extern "C"
{
#endif

    int poll(struct pollfd *fds, nfds_t count, int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif
#endif
