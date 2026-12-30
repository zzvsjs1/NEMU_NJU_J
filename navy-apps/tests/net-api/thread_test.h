#ifndef NAVY_NET_THREAD_TEST_H
#define NAVY_NET_THREAD_TEST_H

#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHECK(expr) \
    do \
    { \
        if (!(expr)) \
        { \
            fprintf(stderr, "Network thread test failed at %s:%d, %s (errno %d)\n", __FILE__, __LINE__, #expr, errno); \
            _exit(1); \
        } \
    } while (0)

#ifdef __cplusplus
extern "C"
{
#endif

    void test_socket_cancel(const struct sockaddr_in *peer);
    void test_thread_udp(const struct sockaddr_in *peer);
    void test_thread_tcp(const struct sockaddr_in *peer);
    void test_thread_dns(const struct sockaddr_in *peer);
    void test_thread_server(const struct sockaddr_in *peer);

#ifdef __cplusplus
}
#endif

#endif
