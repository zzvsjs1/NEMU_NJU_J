/// @file
/// @brief Navy IPv4 address conversion and DNS lookup interfaces.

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

    /**
     * @brief Resolve a DNS name through the single-address IPv4 subset of SYS_getaddrinfo.
     * @param name NUL-terminated name passed to the resolver.
     * @param[out] address IPv4 address in network byte order on success.
     * @return Zero on success or -1 with errno set.
     */
    int resolve_ipv4(const char *name, struct in_addr *address);

#ifdef __cplusplus
}
#endif
#endif
