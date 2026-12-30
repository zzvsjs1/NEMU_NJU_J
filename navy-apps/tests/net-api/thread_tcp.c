#include "thread_test.h"
#include <stdint.h>
#include <sys/socket.h>

typedef struct
{
    const struct sockaddr_in *peer;
    pthread_barrier_t barrier;
    int fd[2];
} TcpPair;

static void rendezvous(TcpPair *pair)
{
    int result = pthread_barrier_wait(&pair->barrier);
    CHECK(result == 0 || result == PTHREAD_BARRIER_SERIAL_THREAD);
}

static void exchange(TcpPair *pair, unsigned side)
{
    int tx = pair->fd[side];
    int rx = pair->fd[1 - side];

    /* Start independent connects together. Neither side may read the other
     * socket until its handshake has completed. */
    rendezvous(pair);
    CHECK(connect(tx, (const struct sockaddr *)pair->peer, sizeof(*pair->peer)) == 0);
    rendezvous(pair);

    /* The peer withholds both echoes until it has checked both requests.
     * Each transfer exceeds the TCP window and carries a distinct pattern. */
    uint8_t request[6144];
    const uint8_t tag = side ? 'B' : 'A';
    for (size_t i = 0; i < sizeof(request); ++i)
    {
        request[i] = (uint8_t)i ^ tag;
    }

    for (size_t sent = 0; sent < sizeof(request);)
    {
        ssize_t n = send(tx, request + sent, sizeof(request) - sent, 0);
        CHECK(n > 0 && (size_t)n <= sizeof(request) - sent);
        sent += n;
    }

    /* Read the other thread's stream, including a separate EOF check. */
    const uint8_t other_tag = side ? 'A' : 'B';
    uint8_t buffer[257];
    for (size_t done = 0; done < sizeof(request);)
    {
        ssize_t n = recv(rx, buffer, sizeof(buffer), 0);
        CHECK(n > 0 && (size_t)n <= sizeof(buffer) && (size_t)n <= sizeof(request) - done);

        for (ssize_t i = 0; i < n; ++i)
        {
            CHECK(buffer[i] == ((uint8_t)(done + i) ^ other_tag));
        }

        done += n;
    }

    CHECK(recv(rx, buffer, 1, 0) == 0);
}

static void *worker(void *arg)
{
    exchange(arg, 1);
    return NULL;
}

void test_thread_tcp(const struct sockaddr_in *peer)
{
    TcpPair pair = {.peer = peer};
    pair.fd[0] = socket(AF_INET, SOCK_STREAM, 0);
    pair.fd[1] = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(pair.fd[0] >= 0 && pair.fd[1] >= 0 && pair.fd[0] != pair.fd[1]);
    CHECK(pthread_barrier_init(&pair.barrier, NULL, 2) == 0);

    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, worker, &pair) == 0);
    exchange(&pair, 0);
    CHECK(pthread_join(thread, NULL) == 0);
    CHECK(pthread_barrier_destroy(&pair.barrier) == 0);
    CHECK(close(pair.fd[0]) == 0 && close(pair.fd[1]) == 0);
}
