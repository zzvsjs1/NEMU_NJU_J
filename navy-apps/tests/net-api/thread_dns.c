#include "thread_test.h"
#include <arpa/inet.h>

typedef struct
{
    const char *name;
    struct in_addr address;
} Lookup;

static void *resolve(void *arg)
{
    Lookup *lookup = arg;
    CHECK(resolve_ipv4(lookup->name, &lookup->address) == 0);
    return lookup;
}

void test_thread_dns(const struct sockaddr_in *peer)
{
    Lookup abandoned = {.name = "abandon.test"};
    Lookup delayed = {.name = "delayed.test"};
    pthread_t cancelled;
    pthread_t pending;
    CHECK(pthread_create(&cancelled, NULL, resolve, &abandoned) == 0);
    CHECK(pthread_create(&pending, NULL, resolve, &delayed) == 0);

    /* The peer returns NXDOMAIN only once it holds both other requests.
     * No scheduling delay or cached response can stand in for overlap. */
    struct in_addr address = {0};
    CHECK(resolve_ipv4("reject.test", &address) == -1 && errno == EHOSTUNREACH);
    CHECK(pthread_cancel(cancelled) == 0);
    void *result;
    CHECK(pthread_join(cancelled, &result) == 0 && result == PTHREAD_CANCELED);

    /* Release the late callback and the live request in the same batch.
     * Neither may overwrite the address returned to the calling thread. */
    struct in_addr expected;
    CHECK(inet_pton(AF_INET, "192.0.2.1", &expected) == 1);
    CHECK(resolve_ipv4("release.test", &address) == 0 && address.s_addr == expected.s_addr);
    CHECK(pthread_join(pending, &result) == 0 && result == &delayed);
    CHECK(delayed.address.s_addr == peer->sin_addr.s_addr);
    CHECK(abandoned.address.s_addr == 0);
}
