#pragma once

#if !defined(__NAVY__) || defined(__ISA_NATIVE__)
#include_next <arpa/inet.h>
#else
#include <netinet/in.h>

#ifdef __cplusplus
extern "C"
{
#endif

    int inet_pton(int family, const char *text, void *address);
    const char *inet_ntop(int family, const void *address, char *text, socklen_t size);

    /* SYS_getaddrinfo currently returns a single IPv4 result. IPv6 is unsupported.
     * Return 0 with a network-order address or -1 with errno set. */
    int resolve_ipv4(const char *name, struct in_addr *address);

#ifdef __cplusplus
}
#endif
#endif
