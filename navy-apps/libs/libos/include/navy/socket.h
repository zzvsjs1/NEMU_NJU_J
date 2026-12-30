#ifndef NAVY_SOCKET_H
#define NAVY_SOCKET_H

#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

#ifdef __NAVY_PTHREAD__
#include <pthread.h>
#include <reent.h>
#endif

namespace navy
{
/* A live Socket owns one descriptor. Moving or closing it sets fd_ to -1,
 * so the old object's destructor cannot close a reused descriptor. */
class Socket
{
  public:
    explicit Socket(int type) noexcept : fd_(::socket(AF_INET, type, 0))
    {
    }

    Socket(const Socket &) = delete;
    Socket &operator=(const Socket &) = delete;

    Socket(Socket &&other) noexcept : fd_(std::exchange(other.fd_, -1))
    {
    }

    Socket &operator=(Socket &&other) noexcept
    {
        if (this != &other)
        {
            close_preserving_errno();
            fd_ = std::exchange(other.fd_, -1);
        }

        return *this;
    }

    ~Socket() noexcept
    {
        close_preserving_errno();
    }

    [[nodiscard]] explicit operator bool() const noexcept
    {
        return fd_ >= 0;
    }

    // The caller borrows this descriptor. Ownership remains with the socket.
    [[nodiscard]] int native_handle() const noexcept
    {
        return fd_;
    }

    int bind(const sockaddr_in &local) const noexcept
    {
        return ::bind(fd_, reinterpret_cast<const sockaddr *>(&local), sizeof(local));
    }

    int listen(int backlog) const noexcept
    {
        return ::listen(fd_, backlog);
    }

    [[nodiscard]] Socket accept(sockaddr_in *peer = nullptr) const noexcept
    {
        // Adopt the accepted descriptor directly. The listener keeps its own.
        Socket connection;
        socklen_t length = sizeof(sockaddr_in);
        connection.fd_ = ::accept(fd_, reinterpret_cast<sockaddr *>(peer), peer ? &length : nullptr);
        return connection;
    }

    int connect(const sockaddr_in &peer) const noexcept
    {
        return ::connect(fd_, reinterpret_cast<const sockaddr *>(&peer), sizeof(peer));
    }

    ssize_t send(const void *buffer, size_t length) const noexcept
    {
        return ::send(fd_, buffer, length, 0);
    }

    ssize_t recv(void *buffer, size_t length) const noexcept
    {
        return ::recv(fd_, buffer, length, 0);
    }

    int close() noexcept
    {
        if (fd_ < 0)
        {
            return 0;
        }

        const int result = close_descriptor();
#ifdef __NAVY_PTHREAD__
        // Honour a pending request only after ownership and the kernel agree.
        pthread_testcancel();
#endif
        return result;
    }

  private:
    Socket() noexcept = default;

    int close_descriptor() noexcept
    {
        const int fd = std::exchange(fd_, -1);
#ifdef __NAVY_PTHREAD__
        // Navy's public close checks cancellation before entering the kernel.
        // Use Newlib's non-cancelling entry while relinquishing ownership.
        return ::_close_r(_REENT, fd);
#else
        return ::close(fd);
#endif
    }

    void close_preserving_errno() noexcept
    {
        // Destruction and move assignment must finish without a cancellation
        // point and preserve the error from the preceding socket operation.
        if (fd_ >= 0)
        {
            const int saved_errno = errno;
            close_descriptor();
            errno = saved_errno;
        }
    }

    int fd_ = -1;
};
} // namespace navy

#endif
