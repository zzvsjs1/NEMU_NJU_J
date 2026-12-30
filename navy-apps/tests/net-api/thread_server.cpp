#include "thread_test.h"
#include <navy/socket.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <stddef.h>

namespace
{
struct Acceptor
{
    int listener;
    int started = 0;
    int client = -1;
};

void *accept_one(void *argument)
{
    auto &worker = *static_cast<Acceptor *>(argument);
    __atomic_store_n(&worker.started, 1, __ATOMIC_RELEASE);
    worker.client = accept(worker.listener, nullptr, nullptr);
    return nullptr;
}

pthread_t start_accept(Acceptor &worker)
{
    pthread_t thread;
    CHECK(pthread_create(&thread, nullptr, accept_one, &worker) == 0);

    while (!__atomic_load_n(&worker.started, __ATOMIC_ACQUIRE))
    {
        CHECK(sched_yield() == 0);
    }

    // Give a worker preempted after publishing started a turn to block.
    CHECK(sched_yield() == 0);
    return thread;
}

void check_listener(int fd, bool ready)
{
    pollfd watch{fd, POLLIN | POLLOUT, 0};
    CHECK(poll(&watch, 1, ready ? 5000 : 0) == (ready ? 1 : 0));
    CHECK(watch.revents == (ready ? POLLIN : 0));
}

void check_descriptor_limit(int fd)
{
    // Only the main thread is running and all lower descriptors are live.
    // A failed accept must leave the oldest client at the head of the queue.
    const int first = dup(fd);
    CHECK(first >= 0);
    int end = first + 1;
    int copy;
    while ((copy = dup(fd)) >= 0)
    {
        CHECK(copy == end);
        ++end;
    }

    CHECK(errno == EMFILE);
    CHECK(accept(fd, nullptr, nullptr) == -1 && errno == EMFILE);
    for (int i = first; i < end; ++i)
    {
        CHECK(close(i) == 0);
    }
}

void exchange(int fd, char expected)
{
    // The peer sends data and FIN before reading our reply. Closing the
    // listener must leave both halves of every accepted socket intact.
    char byte;
    CHECK(recv(fd, &byte, 1, 0) == 1 && byte == expected);
    CHECK(recv(fd, &byte, 1, 0) == 0);
    CHECK(send(fd, &expected, 1, 0) == 1);
}
} // namespace

void test_thread_server(const sockaddr_in *peer)
{
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = peer->sin_port;
    local.sin_addr.s_addr = htonl(INADDR_ANY);

    // A failed bind must leave the socket available. TCP and UDP have
    // separate port spaces, but two UDP endpoints cannot claim this port.
    navy::Socket control(SOCK_DGRAM);
    CHECK(control && control.bind(*peer) == -1 && errno == EADDRNOTAVAIL);
    CHECK(control.bind(local) == 0);
    CHECK(control.listen(2) == -1 && errno == EOPNOTSUPP);
    CHECK(!control.accept() && errno == EOPNOTSUPP);
    {
        navy::Socket duplicate(SOCK_DGRAM);
        CHECK(duplicate && duplicate.bind(local) == -1 && errno == EADDRINUSE);
        // Trigger a datagram to the bound port before connecting control.
        CHECK(duplicate.connect(*peer) == 0 && duplicate.send("U", 1) == 1);
        char datagram;
        CHECK(control.recv(&datagram, 1) == 1 && datagram == 'U');
    }

    CHECK(control.connect(*peer) == 0);
    navy::Socket listener(SOCK_STREAM);
    CHECK(listener && listener.bind(local) == 0);
    CHECK(!listener.accept() && errno == EINVAL);
    CHECK(listener.listen(2) == 0);
    const int fd = listener.native_handle();
    check_listener(fd, false);
    CHECK(fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
    CHECK(!listener.accept() && errno == EAGAIN);
    CHECK(fcntl(fd, F_SETFL, 0) == 0);

    // No client can arrive until the next UDP command. Cancelling a
    // waiter must not consume the connection requested by its successor.
    Acceptor cancelled{fd};
    pthread_t thread = start_accept(cancelled);
    void *result = nullptr;
    CHECK(pthread_cancel(thread) == 0);
    CHECK(pthread_join(thread, &result) == 0 && result == PTHREAD_CANCELED);

    Acceptor blocked{fd};
    thread = start_accept(blocked);
    CHECK(control.send("W", 1) == 1);
    CHECK(pthread_join(thread, nullptr) == 0 && blocked.client >= 0);
    check_listener(fd, false);

    // A reset before accept must remove the child and free backlog space.
    CHECK(control.send("R", 1) == 1);
    check_listener(fd, true);
    CHECK(control.send("X", 1) == 1);
    char reset;
    CHECK(control.recv(&reset, 1) == 1 && reset == 'X');
    check_listener(fd, false);

    // Leave A in the queue while B connects. The peer returns their
    // actual source ports after both handshakes, in network byte order.
    CHECK(control.send("A", 1) == 1);
    check_listener(fd, true);
    CHECK(control.send("B", 1) == 1);
    in_port_t ports[2];
    CHECK(control.recv(ports, sizeof(ports)) == sizeof(ports));
    CHECK(ports[0] && ports[1] && ports[0] != ports[1]);

    sockaddr_in remote{};
    CHECK(accept(fd, reinterpret_cast<sockaddr *>(&remote), nullptr) == -1 && errno == EFAULT);
    check_descriptor_limit(fd);
    navy::Socket first = listener.accept(&remote);
    CHECK(first && remote.sin_family == AF_INET && remote.sin_port == ports[0] && remote.sin_addr.s_addr == peer->sin_addr.s_addr);
    check_listener(fd, true);

    // A short output buffer receives a prefix and the full address length.
    remote.sin_addr.s_addr = 0;
    socklen_t size = offsetof(sockaddr_in, sin_addr);
    const int second = accept(fd, reinterpret_cast<sockaddr *>(&remote), &size);
    CHECK(second >= 0 && size == sizeof(remote) && remote.sin_port == ports[1] && remote.sin_addr.s_addr == 0);
    check_listener(fd, false);

    // The peer also checks that the unaccepted connection is torn down.
    CHECK(control.send("D", 1) == 1);
    check_listener(fd, true);
    CHECK(listener.close() == 0);
    exchange(blocked.client, 'W');
    exchange(first.native_handle(), 'A');
    exchange(second, 'B');
    CHECK(close(blocked.client) == 0 && close(second) == 0);
    CHECK(first.close() == 0);
    char done;
    CHECK(control.recv(&done, 1) == 1 && done == '+');
}
