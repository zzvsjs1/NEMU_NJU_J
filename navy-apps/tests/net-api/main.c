#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(NET_THREAD_TEST) || defined(NET_SERVER_TEST)
#include "thread_test.h"
#endif

_Static_assert(sizeof(struct sockaddr_in) == 16, "IPv4 socket address size");
_Static_assert(offsetof(struct sockaddr_in, sin_port) == 2, "IPv4 port offset");
_Static_assert(offsetof(struct sockaddr_in, sin_addr) == 4, "IPv4 address offset");
_Static_assert(NET_TEST_PORT > 0 && NET_TEST_PORT <= 65535, "invalid peer port");

int net_api_tcp(const struct sockaddr_in *peer);

static int check_datagram(const struct sockaddr_in *peer)
{
    /* Include both NUL bytes in the payload. An extra byte of receive space
     * makes an oversized datagram distinguishable from a perfect echo. */
    const char request[] = "navy\0udp";
    char reply[sizeof(request) + 1];
    const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    if (fd < 0)
    {
        return -1;
    }

    int result = -1;

    if (connect(fd, (const struct sockaddr *)peer, sizeof(*peer)) == 0 && send(fd, request, sizeof(request), 0) == sizeof(request))
    {
        const ssize_t count = recv(fd, reply, sizeof(reply), 0);

        if (count == sizeof(request) && memcmp(request, reply, sizeof(request)) == 0)
        {
            result = 0;
        }
        else if (count >= 0)
        {
            errno = EIO;
        }
    }

    /* Report the first failure even if releasing the socket also fails. */
    const int saved_errno = errno;

    if (close(fd) < 0 && result == 0)
    {
        return -1;
    }

    errno = saved_errno;
    return result;
}

int main(int argc, char **argv)
{
    const char *host = argc > 1 ? argv[1] : NET_TEST_HOST;
    struct sockaddr_in peer = {.sin_family = AF_INET, .sin_port = htons(NET_TEST_PORT)};

    if (inet_pton(AF_INET, host, &peer.sin_addr) != 1)
    {
#ifdef __ISA_NATIVE__
        return 1;
#else
        if (resolve_ipv4(host, &peer.sin_addr) < 0)
        {
            printf("DNS failed for %s (errno %d)\n", host, errno);
            return 1;
        }
#endif
    }

    char address[INET_ADDRSTRLEN];

    if (!inet_ntop(AF_INET, &peer.sin_addr, address, sizeof(address)) || ntohs(peer.sin_port) != NET_TEST_PORT ||
        htonl(ntohl(peer.sin_addr.s_addr)) != peer.sin_addr.s_addr)
    {
        return 1;
    }

    printf("Network peer %s port %u\n", address, (unsigned)ntohs(peer.sin_port));

    if (check_datagram(&peer) < 0)
    {
        printf("UDP echo failed (errno %d)\n", errno);
        return 1;
    }

    printf("NAVY UDP PASS\n");

    for (int connection = 0; connection < 3; ++connection)
    {
        if (net_api_tcp(&peer) < 0)
        {
            printf("TCP exchange %d failed (errno %d)\n", connection + 1, errno);
            return 1;
        }
    }

    printf("NAVY TCP PASS\n");

#ifdef NET_SERVER_TEST
    test_thread_server(&peer);
    puts("NAVY SERVER PASS");
#endif

#ifdef NET_THREAD_TEST
    test_socket_cancel(&peer);
    puts("NAVY SOCKET CANCEL PASS");
    test_thread_dns(&peer);
    puts("NAVY THREAD DNS PASS");
    test_thread_tcp(&peer);
    puts("NAVY THREAD TCP PASS");
    test_thread_udp(&peer);
    puts("NAVY THREAD UDP TIMEOUT PASS");
#endif

    return 0;
}
