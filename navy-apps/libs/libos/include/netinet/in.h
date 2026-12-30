#ifndef NAVY_NETINET_IN_H
#define NAVY_NETINET_IN_H

#if !defined(__NAVY__) || defined(__ISA_NATIVE__)
#include_next <netinet/in.h>
#else
#include <sys/socket.h>

#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define INET_ADDRSTRLEN 16
#define INADDR_ANY ((in_addr_t)0)

#ifndef _IN_ADDR_T_DECLARED
typedef uint32_t in_addr_t;
#define _IN_ADDR_T_DECLARED
#endif

#ifndef _IN_PORT_T_DECLARED
typedef uint16_t in_port_t;
#define _IN_PORT_T_DECLARED
#endif

struct in_addr
{
    in_addr_t s_addr;
};

/* The family uses the guest's native byte order. Keep the port and IPv4
 * address in network byte order across the system call boundary. */
struct sockaddr_in
{
    sa_family_t sin_family;
    in_port_t sin_port;
    struct in_addr sin_addr;
    uint8_t sin_zero[8];
};

#ifdef __cplusplus
extern "C"
{
#endif

    uint16_t htons(uint16_t host);
    uint16_t ntohs(uint16_t network);
    uint32_t htonl(uint32_t host);
    uint32_t ntohl(uint32_t network);

#ifdef __cplusplus
}
#endif
#endif

#endif
