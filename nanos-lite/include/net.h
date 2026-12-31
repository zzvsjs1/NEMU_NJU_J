#pragma once

#include <common.h>
#include <nanos_socket_limits.h>
#include <nanos_syscall_abi.h>

typedef struct NetSocket NetSocket;
typedef struct NetLookup NetLookup;

enum
{
    /* A blocking network call shares one ten-second deadline across retries.
     * accept() may wait indefinitely for the next connection. */
    NANOS_NET_TIMEOUT_US = 10 * 1000 * 1000,
};

/*
 * The kernel serialises all lwIP calls on its event path. net_poll() also
 * drives DHCP and protocol timers, even when no frames have arrived.
 */
void net_init(void);
void net_poll(void);
bool net_ready(void);
int net_poll_events(const NetSocket *socket);
bool net_lookup_ready(const NetLookup *lookup);

/*
 * Operations return a non-negative result or a negated Navy errno. Retry
 * after -EAGAIN or poll the same peer after -EINPROGRESS. Neither result
 * keeps a reference to the caller's buffer. A zero-length result from a
 * non-empty TCP receive means EOF.
 */
int net_socket(int domain, int type, int protocol, NetSocket **out);
int net_bind(NetSocket *socket, const NanosSockAddr4 *address);
int net_listen(NetSocket *socket, int backlog);
int net_accept(NetSocket *listener, NanosSockAddr4 *peer, NetSocket **out);
int net_connect(NetSocket *socket, const NanosSockAddr4 *address);
intptr_t net_send(NetSocket *socket, const void *data, size_t length);
intptr_t net_recv(NetSocket *socket, void *data, size_t length);
void net_close(NetSocket *socket);

/*
 * Start with *pending == NULL and reuse the same slot on each syscall retry.
 * Release a non-NULL lookup on completion or timeout, then clear the slot.
 */
int net_resolve_ipv4(NetLookup **pending, const char *name, size_t length, uint32_t *address);
void net_lookup_release(NetLookup *lookup);
