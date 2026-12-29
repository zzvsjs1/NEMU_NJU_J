#ifndef NAVY_SOCKET_H
#define NAVY_SOCKET_H

#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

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
        return fd_ < 0 ? 0 : ::close(std::exchange(fd_, -1));
    }

  private:
    void close_preserving_errno() noexcept
    {
        // Implicit cleanup must preserve the error from connect, send or recv.
        const int saved_errno = errno;
        close();
        errno = saved_errno;
    }

    int fd_;
};
} // namespace navy

#endif
