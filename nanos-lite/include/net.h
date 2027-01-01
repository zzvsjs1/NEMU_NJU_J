/// @file
/// @brief Non-blocking IPv4 operations serialised by the Nanos event handler.
///
/// Socket operations return a non-negative result or a negated Navy errno.
/// The syscall layer handles retries and deadlines. A transient error leaves
/// ownership of the caller's buffers with the caller.

#pragma once

#include <common.h>
#include <nanos_socket_limits.h>
#include <nanos_syscall_abi.h>

typedef struct NetSocket NetSocket;
typedef struct NetLookup NetLookup;

enum
{
    /// One deadline covers all retries. An idle accept may wait indefinitely.
    NANOS_NET_TIMEOUT_US = 10 * 1000 * 1000,
};

/** @brief Register the Ethernet interface and start DHCP when AM provides a network device. */
void net_init(void);

/** @brief Deliver a bounded batch of frames and run protocol timers even when the receive queue is empty. */
void net_poll(void);

/** @brief Report whether the interface has obtained an IPv4 address through DHCP. */
bool net_ready(void);

/** @brief Return the socket's current readiness and error bits for descriptor polling. */
int net_poll_events(const NetSocket *socket);

/**
 * @brief Check whether an IPv4 lookup can make progress.
 * @param lookup Pending request, or NULL while waiting for a DHCP lease.
 * @return True when the lease is ready or the pending request has a result, including failure.
 */
bool net_lookup_ready(const NetLookup *lookup);

/**
 * @brief Create an IPv4 socket and transfer ownership through the output pointer on success.
 * @return Zero or a negative error. Release a successful result with net_close().
 */
int net_socket(int domain, int type, int protocol, NetSocket **out);

/** @brief Associate a socket with a local IPv4 address and port in network byte order. */
int net_bind(NetSocket *socket, const NanosSockAddr4 *address);

/** @brief Start a TCP listener or update the existing listener's backlog. */
int net_listen(NetSocket *socket, int backlog);

/**
 * @brief Take a queued TCP connection and report its peer address.
 * @return Zero with a new socket on success, -EAGAIN for an empty queue or another negative error.
 */
int net_accept(NetSocket *listener, NanosSockAddr4 *peer, NetSocket **out);

/**
 * @brief Select a UDP peer or start a TCP connection.
 * @note After -EINPROGRESS, retry with the same peer to observe completion.
 */
int net_connect(NetSocket *socket, const NanosSockAddr4 *address);

/** @brief Attempt one transfer. TCP may accept a prefix while UDP sends a single datagram. */
intptr_t net_send(NetSocket *socket, const void *data, size_t length);

/**
 * @brief Read queued data or return -EAGAIN if the operation would block.
 * @note Zero for a non-empty TCP request indicates EOF. A short UDP buffer discards the remaining datagram bytes.
 */
intptr_t net_recv(NetSocket *socket, void *data, size_t length);

/** @brief Release the socket after the final reference to its open description is dropped. */
void net_close(NetSocket *socket);

/**
 * @brief Start or resume a single IPv4 name lookup.
 * @param[in,out] pending Initially NULL. Preserve this slot across retries and release any lookup when finished.
 * @param name Counted DNS name, without a trailing NUL.
 * @param length Name length in bytes.
 * @param[out] address IPv4 address in network byte order on success.
 * @return Zero on success, -EAGAIN while awaiting DHCP or DNS, or another negative error.
 */
int net_resolve_ipv4(NetLookup **pending, const char *name, size_t length, uint32_t *address);

/**
 * @brief Relinquish a non-null DNS request after completion, cancellation or timeout.
 * @note A pending callback retains the request until it can safely free it. Clear the caller's slot after release.
 */
void net_lookup_release(NetLookup *lookup);
