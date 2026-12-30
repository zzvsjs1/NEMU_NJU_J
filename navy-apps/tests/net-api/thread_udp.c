#include "thread_test.h"
#include <poll.h>
#include <sched.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

typedef struct
{
    int fd;
    int started;
    ssize_t result;
    int error;
    short events;
    char data[16];
} Waiter;

static int open_datagram(const struct sockaddr_in *peer)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(fd >= 0);
    CHECK(connect(fd, (const struct sockaddr *)peer, sizeof(*peer)) == 0);
    return fd;
}

static void *receive(void *argument)
{
    Waiter *waiter = argument;
    __atomic_store_n(&waiter->started, 1, __ATOMIC_RELEASE);
    waiter->result = recv(waiter->fd, waiter->data, sizeof(waiter->data), 0);
    waiter->error = errno;
    return NULL;
}

static void *poll_for_input(void *argument)
{
    Waiter *waiter = argument;
    struct pollfd descriptor = {.fd = waiter->fd, .events = POLLIN};
    __atomic_store_n(&waiter->started, 1, __ATOMIC_RELEASE);
    waiter->result = poll(&descriptor, 1, -1);
    waiter->events = descriptor.revents;
    return NULL;
}

static pthread_t start_waiter(Waiter *waiter, void *(*entry)(void *))
{
    pthread_t worker;
    CHECK(pthread_create(&worker, NULL, entry, waiter) == 0);
    while (!__atomic_load_n(&waiter->started, __ATOMIC_ACQUIRE))
    {
        CHECK(sched_yield() == 0);
    }

    /* As in wait-test, give a worker preempted just after publishing
     * started its turn to enter the blocking syscall. */
    CHECK(sched_yield() == 0);
    return worker;
}

static void send_message(int fd, const char *message)
{
    size_t length = strlen(message);
    CHECK(send(fd, message, length, 0) == (ssize_t)length);
}

static void check_reply(int fd, const char *message)
{
    char reply[16];
    size_t length = strlen(message);
    CHECK(recv(fd, reply, sizeof(reply), 0) == (ssize_t)length && memcmp(reply, message, length) == 0);
}

static void complete_receive(pthread_t worker, Waiter *waiter, const char *message)
{
    send_message(waiter->fd, message);
    CHECK(pthread_join(worker, NULL) == 0);
    size_t length = strlen(message);
    CHECK(waiter->result == (ssize_t)length && memcmp(waiter->data, message, length) == 0);
}

static void check_cancellation(int fd)
{
    /* The caller owns the socket throughout. Cancelling a blocked reader
     * must leave it usable, with no stale waiter consuming the next reply. */
    for (int i = 0; i < 10; ++i)
    {
        Waiter blocked = {.fd = fd};
        pthread_t worker = start_waiter(&blocked, receive);
        void *result;
        CHECK(pthread_cancel(worker) == 0);
        CHECK(pthread_join(worker, &result) == 0 && result == PTHREAD_CANCELED);

        send_message(fd, "cancel");
        check_reply(fd, "cancel");
    }
}

static void check_reuse(int fd, const struct sockaddr_in *peer)
{
    int replacement = open_datagram(peer);
    Waiter reader = {.fd = fd};
    Waiter poller = {.fd = fd};
    pthread_t first = start_waiter(&reader, receive);
    pthread_t second = start_waiter(&poller, poll_for_input);

    /* Queue a reply on the replacement before joining the old waiters.
     * Neither wait may follow the descriptor number to its new socket. */
    CHECK(dup2(replacement, fd) == fd);
    CHECK(close(replacement) == 0);
    send_message(fd, "reuse");
    CHECK(pthread_join(first, NULL) == 0 && reader.result == -1 && reader.error == EBADF);
    CHECK(pthread_join(second, NULL) == 0 && poller.result == 1 && poller.events == POLLNVAL);

    check_reply(fd, "reuse");
}

static uint64_t monotonic_ms(void)
{
    struct timespec now;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void test_thread_udp(const struct sockaddr_in *peer)
{
    /* Exercise the documented ten-second receive deadline while other
     * threads complete, cancel and invalidate waits on a different socket. */
    const uint64_t timeout_ms = 10000;
    int silent = open_datagram(peer);
    Waiter first = {.fd = silent};
    uint64_t start = monotonic_ms();
    pthread_t expiring = start_waiter(&first, receive);

    int active = open_datagram(peer);
    Waiter reader = {.fd = active};
    pthread_t worker = start_waiter(&reader, receive);
    complete_receive(worker, &reader, "shared");
    check_cancellation(active);
    check_reuse(active, peer);
    CHECK(close(active) == 0);

    /* Stagger two receivers on the same socket. The earlier call must time
     * out independently and leave the later one waiting for its own reply. */
    uint64_t elapsed = monotonic_ms() - start;
    if (elapsed < timeout_ms / 2)
    {
        struct pollfd watch = {.fd = silent, .events = POLLIN};
        CHECK(poll(&watch, 1, (int)(timeout_ms / 2 - elapsed)) == 0);
    }

    uint64_t second_start = monotonic_ms();
    CHECK(second_start - start < timeout_ms);
    Waiter second = {.fd = silent};
    pthread_t pending = start_waiter(&second, receive);
    CHECK(pthread_join(expiring, NULL) == 0 && first.result == -1 && first.error == ETIMEDOUT);
    uint64_t expired = monotonic_ms();
    CHECK(expired - start >= timeout_ms && expired - second_start < timeout_ms);
    complete_receive(pending, &second, "timeout");
    CHECK(close(silent) == 0);
}
