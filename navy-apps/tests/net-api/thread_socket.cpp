#include "thread_test.h"
#include <navy/socket.h>
#include <fcntl.h>

namespace
{
void expect_closed(int fd)
{
    CHECK(fcntl(fd, F_GETFL) == -1 && errno == EBADF);
}

void *cancel_close(void *argument)
{
    auto &socket = *static_cast<navy::Socket *>(argument);
    CHECK(pthread_cancel(pthread_self()) == 0);
    socket.close();
    return nullptr;
}

struct Receiver
{
    const sockaddr_in *peer;
    int fd;
};

void close_owner(void *argument)
{
    static_cast<navy::Socket *>(argument)->close();
}

void *cancel_receive(void *argument)
{
    auto &receiver = *static_cast<Receiver *>(argument);
    navy::Socket owner(SOCK_DGRAM);
    CHECK(owner);
    // pthread_exit runs registered handlers without unwinding C++ stack
    // frames. Register the owner, never a borrowed descriptor number.
    pthread_cleanup_push(close_owner, &owner);
    CHECK(owner.connect(*receiver.peer) == 0);
    receiver.fd = owner.native_handle();
    CHECK(pthread_cancel(pthread_self()) == 0);
    char byte;
    owner.recv(&byte, 1);
    pthread_cleanup_pop(0);
    return nullptr;
}

struct Cleanup
{
    navy::Socket destination{SOCK_DGRAM};
    bool finished = false;
};

void *cancel_implicit_cleanup(void *argument)
{
    auto &cleanup = *static_cast<Cleanup *>(argument);
    auto &destination = cleanup.destination;
    navy::Socket source(SOCK_DGRAM);
    CHECK(source);
    const int old_fd = destination.native_handle();
    const int new_fd = source.native_handle();
    int temporary_fd;

    {
        navy::Socket temporary(SOCK_DGRAM);
        CHECK(temporary);
        temporary_fd = temporary.native_handle();
        CHECK(pthread_cancel(pthread_self()) == 0);

        // Neither replacing an owner nor destroying one may interrupt cleanup.
        errno = EDOM;
        destination = std::move(source);
    }

    CHECK(errno == EDOM && !source && destination.native_handle() == new_fd);
    expect_closed(old_fd);
    expect_closed(temporary_fd);
    cleanup.finished = true;
    pthread_testcancel();
    return nullptr;
}

void join_cancelled(pthread_t thread)
{
    void *result = nullptr;
    CHECK(pthread_join(thread, &result) == 0 && result == PTHREAD_CANCELED);
}
} // namespace

void test_socket_cancel(const sockaddr_in *peer)
{
    // The owner survives the worker. No other thread opens a descriptor
    // between cancellation and the check for an orphaned kernel handle.
    navy::Socket socket(SOCK_DGRAM);
    CHECK(socket);
    const int fd = socket.native_handle();
    pthread_t worker;
    CHECK(pthread_create(&worker, nullptr, cancel_close, &socket) == 0);
    join_cancelled(worker);
    CHECK(!socket);
    expect_closed(fd);

    Cleanup cleanup;
    CHECK(cleanup.destination);
    CHECK(pthread_create(&worker, nullptr, cancel_implicit_cleanup, &cleanup) == 0);
    join_cancelled(worker);
    CHECK(cleanup.finished && fcntl(cleanup.destination.native_handle(), F_GETFL) >= 0);
    CHECK(cleanup.destination.close() == 0);

    Receiver receiver{peer, -1};
    CHECK(pthread_create(&worker, nullptr, cancel_receive, &receiver) == 0);
    join_cancelled(worker);
    CHECK(receiver.fd >= 0);
    expect_closed(receiver.fd);
}
