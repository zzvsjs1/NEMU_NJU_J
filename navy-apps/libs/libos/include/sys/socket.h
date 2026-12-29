#ifndef NAVY_SYS_SOCKET_H
#define NAVY_SYS_SOCKET_H

#if !defined(__NAVY__) || defined(__ISA_NATIVE__)
#include_next <sys/socket.h>
#else
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2

typedef uint16_t sa_family_t;
typedef uint32_t socklen_t;

struct sockaddr
{
    sa_family_t sa_family;
    char sa_data[14];
};

#ifdef __cplusplus
extern "C"
{
#endif

    int socket(int domain, int type, int protocol);
    int connect(int fd, const struct sockaddr *address, socklen_t length);

    /* Connected TCP and UDP clients currently accept only flags == 0. */
    ssize_t send(int fd, const void *buffer, size_t length, int flags);
    ssize_t recv(int fd, void *buffer, size_t length, int flags);

#ifdef __cplusplus
}
#endif
#endif

#endif
