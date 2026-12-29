#include <navy/socket.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <type_traits>
#include <utility>

static_assert(!std::is_copy_constructible_v<navy::Socket>);
static_assert(!std::is_copy_assignable_v<navy::Socket>);
static_assert(std::is_nothrow_move_constructible_v<navy::Socket>);
static_assert(std::is_nothrow_move_assignable_v<navy::Socket>);
static_assert(std::is_nothrow_destructible_v<navy::Socket>);

static int protocol_error()
{
    errno = EIO;
    return -1;
}

static int write_all(const navy::Socket &socket, const unsigned char *data, size_t length)
{
    // Retry only the bytes that did not fit in the TCP send buffer.
    for (size_t sent = 0; sent < length;)
    {
        const ssize_t count = socket.send(data + sent, length - sent);

        if (count < 0)
        {
            return -1;
        }

        if (count == 0)
        {
            return protocol_error();
        }

        sent += count;
    }

    return 0;
}

static int expect_bytes(const navy::Socket &socket, const void *data, size_t length)
{
    const auto *expected = static_cast<const unsigned char *>(data);
    unsigned char buffer[257];

    // A receive may split a reply or span two writes. Cap each read at the
    // remaining byte count so the next protocol field stays in the stream.
    for (size_t done = 0; done < length;)
    {
        const size_t remaining = length - done;
        const ssize_t count = socket.recv(buffer, remaining < sizeof(buffer) ? remaining : sizeof(buffer));

        if (count < 0)
        {
            return -1;
        }

        if (count == 0 || std::memcmp(buffer, expected + done, count) != 0)
        {
            return protocol_error();
        }

        done += count;
    }

    return 0;
}

static int exchange(navy::Socket owner)
{
    if (!owner)
    {
        return protocol_error();
    }

    // Exercise every byte value and exceed both the send buffer and receive window.
    unsigned char request[6144];

    for (size_t i = 0; i < sizeof(request); ++i)
    {
        request[i] = static_cast<unsigned char>(i);
    }

    static constexpr char first_part[] = "first part";
    static constexpr char second_part[] = "second part";
    constexpr unsigned char acknowledgement = '+';

    if (write_all(owner, request, sizeof(request)) < 0 || expect_bytes(owner, first_part, sizeof(first_part) - 1) < 0)
    {
        return -1;
    }

    // The server waits for this acknowledgement before echoing the request.
    // This tests a second receive without relying on packet timing.
    if (write_all(owner, &acknowledgement, 1) < 0 || expect_bytes(owner, request, sizeof(request)) < 0 ||
        expect_bytes(owner, second_part, sizeof(second_part) - 1) < 0)
    {
        return -1;
    }

    unsigned char extra;
    const ssize_t count = owner.recv(&extra, 1);

    if (count < 0)
    {
        return -1;
    }

    return count == 0 ? 0 : protocol_error();
}

extern "C" int net_api_tcp(const sockaddr_in *peer)
{
    navy::Socket client(SOCK_STREAM);

    if (!client || client.connect(*peer) < 0)
    {
        return -1;
    }

    const int fd = client.native_handle();

    if (exchange(std::move(client)) < 0)
    {
        return -1;
    }

    // The by-value owner must release the descriptor before the next
    // connection. Three successful requests alone would not exhaust the pool.
    if (client || fcntl(fd, F_GETFL) != -1 || errno != EBADF)
    {
        return protocol_error();
    }

    return 0;
}
