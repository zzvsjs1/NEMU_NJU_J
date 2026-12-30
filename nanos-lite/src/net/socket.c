#include <net.h>
#include <poll.h>
#include <errno.h>
#include <lwip/netif.h>
#include <lwip/prot/ip4.h>
#include <lwip/prot/udp.h>
#include <lwip/tcp.h>
#include <lwip/udp.h>

struct NetSocket
{
    int type; /* Zero marks a free slot. */

    union
    {
        struct tcp_pcb *tcp;
        struct udp_pcb *udp;
    };

    union
    {
        struct
        {
            uint8_t bytes[TCP_WND];
            size_t head;
            size_t used;

            /* Only a completed connection awaiting accept has a listener.
             * It can already receive data, FIN or a reset in this state. */
            NetSocket *listener;
            NetSocket *next;
        } stream;

        NetSocket *pending;
        struct pbuf *datagram;
    };

    /* A completed handshake leaves both flags set until the caller retries connect(). */
    bool connecting;
    bool connected;
    bool awaiting_ack;
    bool eof;
    int error;
};

/*
 * Duplicated descriptors share one socket through their open file description.
 * Leave room in the PCB pools for DHCP, DNS and recently closed TCP connections.
 */
static NetSocket sockets[NANOS_MAX_SOCKETS];

static NetSocket *free_socket(void)
{
    for (size_t i = 0; i < LENGTH(sockets); ++i)
    {
        if (!sockets[i].type)
        {
            return &sockets[i];
        }
    }

    return NULL;
}

static bool is_listener(const NetSocket *socket)
{
    return socket->type == NANOS_SOCK_STREAM && socket->tcp && socket->tcp->state == LISTEN;
}

static bool tcp_writable(const NetSocket *socket)
{
    /* A sequence of small writes can exhaust the pbuf queue before the
     * byte window is full. Poll and send must agree on both limits. */
    return !socket->awaiting_ack && tcp_sndbuf(socket->tcp) && tcp_sndqueuelen(socket->tcp) < TCP_SND_QUEUELEN;
}

int net_poll_events(const NetSocket *socket)
{
    if (socket->type == NANOS_SOCK_DGRAM)
    {
        return (socket->datagram != NULL ? POLLIN : 0) | (net_ready() ? POLLOUT : 0);
    }

    if (is_listener(socket))
    {
        return socket->pending ? POLLIN : 0;
    }

    int events = socket->stream.used ? POLLIN : 0;
    if (socket->error)
    {
        return events | POLLERR;
    }

    if (socket->eof)
    {
        /* FIN only closes the peer's sending direction. An unrequested
         * POLLHUP would also wake a writer still waiting for an ACK. */
        events |= POLLIN;
    }

    /* An unstarted connect may retry after DHCP. During a handshake a TCP
     * socket is writable only once the established callback has fired. */
    if (socket->connected ? tcp_writable(socket) : (!socket->connecting && net_ready()))
    {
        events |= POLLOUT;
    }

    return events;
}

static int socket_error(err_t error)
{
    switch (error)
    {
    case ERR_OK:
        return 0;
    case ERR_MEM:
    case ERR_BUF:
        return -ENOBUFS;
    case ERR_WOULDBLOCK:
        return -EAGAIN;
    case ERR_TIMEOUT:
        return -ETIMEDOUT;
    case ERR_RTE:
        return -ENETUNREACH;
    case ERR_ABRT:
        return -ECONNABORTED;
    case ERR_RST:
        return -ECONNRESET;
    case ERR_CONN:
        return -ENOTCONN;
    case ERR_CLSD:
        return -EPIPE;
    case ERR_USE:
        return -EADDRINUSE;
    case ERR_IF:
        return -ENETDOWN;
    default:
        return -EINVAL;
    }
}

/* The queue contains at most NANOS_MAX_SOCKETS - 1 children. A reset can
 * remove any one of them before a thread has acquired its descriptor. */
static void unlink_pending(NetSocket *child)
{
    NetSocket **link = &child->stream.listener->pending;
    while (*link != child)
    {
        link = &(*link)->stream.next;
    }

    *link = child->stream.next;
    child->stream.listener = NULL;
    child->stream.next = NULL;
}

static void tcp_failure(void *arg, err_t error)
{
    NetSocket *socket = arg;

    if (socket->stream.listener)
    {
        /* lwIP releases backlog credit when purging the failed PCB. */
        unlink_pending(socket);
        memset(socket, 0, sizeof(*socket));
        return;
    }

    /* lwIP has already freed the PCB. Queued bytes remain readable before the error is reported. */
    socket->tcp = NULL;
    socket->error = !socket->connected && error == ERR_RST ? -ECONNREFUSED : socket_error(error);
}

static err_t tcp_acknowledged(void *arg, struct tcp_pcb *pcb, u16_t length)
{
    NetSocket *socket = arg;
    socket->awaiting_ack = false;
    return ERR_OK;
}

static err_t tcp_established(void *arg, struct tcp_pcb *pcb, err_t error)
{
    NetSocket *socket = arg;
    socket->connected = true;
    return ERR_OK;
}

/* Callers bound each copy by the remaining bytes in the pbuf chain. */
static void copy_received_bytes(const struct pbuf *packet, void *destination, u16_t length, u16_t offset)
{
    const u16_t copied = pbuf_copy_partial(packet, destination, length, offset);

    if (copied != length)
    {
        panic("Incomplete receive buffer copy (%u of %u bytes)", (unsigned)copied, (unsigned)length);
    }
}

static err_t tcp_receive(void *arg, struct tcp_pcb *pcb, struct pbuf *packet, err_t error)
{
    NetSocket *socket = arg;

    if (packet == NULL)
    {
        /* The peer sent FIN. net_recv() drains earlier data before reporting EOF. */
        socket->eof = true;
        return ERR_OK;
    }

    /*
     * Copy into a ring the size of the receive window so a slow reader cannot
     * exhaust the shared pbuf pool with tiny segments. net_recv() restores
     * window credit only as the caller consumes bytes.
     */
    assert(packet->tot_len <= TCP_WND - socket->stream.used);

    const size_t tail = (socket->stream.head + socket->stream.used) % TCP_WND;
    const size_t first = LWIP_MIN(packet->tot_len, TCP_WND - tail);
    const size_t rest = packet->tot_len - first;

    copy_received_bytes(packet, socket->stream.bytes + tail, first, 0);

    if (rest != 0)
    {
        copy_received_bytes(packet, socket->stream.bytes, rest, first);
    }

    socket->stream.used += packet->tot_len;
    pbuf_free(packet);
    return ERR_OK;
}

static void udp_receive(void *arg, struct udp_pcb *pcb, struct pbuf *packet, const ip_addr_t *address, u16_t port)
{
    NetSocket *socket = arg;

    /* Keep one complete datagram for the next read and drop later arrivals until then. */
    if (socket->datagram == NULL)
    {
        socket->datagram = packet;
    }
    else
    {
        pbuf_free(packet);
    }
}

static void attach_stream(NetSocket *socket, struct tcp_pcb *pcb)
{
    socket->tcp = pcb;
    socket->type = NANOS_SOCK_STREAM;
    tcp_arg(pcb, socket);
    tcp_err(pcb, tcp_failure);
    tcp_recv(pcb, tcp_receive);
    tcp_sent(pcb, tcp_acknowledged);
}

static err_t queue_connection(void *arg, struct tcp_pcb *pcb, err_t error)
{
    NetSocket *listener = arg;
    if (error != ERR_OK)
    {
        /* lwIP also calls the listener with a null PCB on memory pressure. */
        return error;
    }

    NetSocket *child = free_socket();
    if (!child)
    {
        /* Returning an error lets lwIP abort this connection itself. */
        return ERR_MEM;
    }

    /* Install callbacks before returning to lwIP. The final handshake
     * packet may already carry application data. Keep the backlog charge
     * until a user thread accepts the child or the connection is dropped. */
    attach_stream(child, pcb);
    child->connected = true;
    child->stream.listener = listener;
    tcp_backlog_delayed(pcb);

    NetSocket **tail = &listener->pending;
    while (*tail)
    {
        tail = &(*tail)->stream.next;
    }

    *tail = child;
    return ERR_OK;
}

int net_socket(int domain, int type, int protocol, NetSocket **out)
{
    if (domain != NANOS_AF_INET)
    {
        return -EAFNOSUPPORT;
    }

    const bool tcp = type == NANOS_SOCK_STREAM;
    const int expected_protocol = tcp ? NANOS_IPPROTO_TCP : NANOS_IPPROTO_UDP;

    if ((!tcp && type != NANOS_SOCK_DGRAM) || (protocol != 0 && protocol != expected_protocol))
    {
        return -EPROTONOSUPPORT;
    }

    if (!netif_default)
    {
        return -ENETDOWN;
    }

    NetSocket *socket = free_socket();
    if (!socket)
    {
        return -ENOBUFS;
    }

    if (tcp)
    {
        struct tcp_pcb *pcb = tcp_new();
        if (!pcb)
        {
            return -ENOBUFS;
        }

        attach_stream(socket, pcb);
    }
    else
    {
        socket->udp = udp_new();
        if (!socket->udp)
        {
            return -ENOBUFS;
        }

        socket->type = type;
        udp_recv(socket->udp, udp_receive, socket);
    }

    *out = socket;
    return 0;
}

int net_bind(NetSocket *socket, const NanosSockAddr4 *address)
{
    if (address->family != NANOS_AF_INET)
    {
        return -EAFNOSUPPORT;
    }

    if (socket->error)
    {
        return socket->error;
    }

    const bool tcp = socket->type == NANOS_SOCK_STREAM;
    if (tcp ? socket->tcp->local_port : socket->udp->local_port)
    {
        return -EINVAL;
    }

    /* Wildcard listeners can start before DHCP. The raw API also permits
     * binding arbitrary IPv4 addresses, so check explicit ones here. */
    if (address->address && (!net_ready() || address->address != ip4_addr_get_u32(netif_ip4_addr(netif_default))))
    {
        return -EADDRNOTAVAIL;
    }

    ip_addr_t ip;
    ip4_addr_set_u32(&ip, address->address);
    const u16_t port = lwip_ntohs(address->port);
    return socket_error(tcp ? tcp_bind(socket->tcp, &ip, port) : udp_bind(socket->udp, &ip, port));
}

int net_listen(NetSocket *socket, int backlog)
{
    if (socket->type != NANOS_SOCK_STREAM)
    {
        return -EOPNOTSUPP;
    }

    if (socket->error)
    {
        return socket->error;
    }

    const u8_t limit = LWIP_MIN(LWIP_MAX(backlog, 1), NANOS_MAX_SOCKETS - 1);
    if (is_listener(socket))
    {
        tcp_backlog_set(socket->tcp, limit);
        return 0;
    }

    if (socket->connected || socket->connecting)
    {
        return -EINVAL;
    }

    if (!socket->tcp->local_port)
    {
        const err_t result = tcp_bind(socket->tcp, IP_ADDR_ANY, 0);
        if (result != ERR_OK)
        {
            return socket_error(result);
        }
    }

    /* Successful conversion frees the original PCB. A listening PCB has
     * no stream callbacks and keeps only the original callback argument. */
    err_t error;
    struct tcp_pcb *listener = tcp_listen_with_backlog_and_err(socket->tcp, limit, &error);
    if (!listener)
    {
        return socket_error(error);
    }

    socket->tcp = listener;
    socket->pending = NULL;
    tcp_accept(listener, queue_connection);
    return 0;
}

int net_accept(NetSocket *listener, NanosSockAddr4 *peer, NetSocket **out)
{
    if (!is_listener(listener))
    {
        return listener->type == NANOS_SOCK_STREAM ? -EINVAL : -EOPNOTSUPP;
    }

    NetSocket *child = listener->pending;
    if (!child)
    {
        return -EAGAIN;
    }

    unlink_pending(child);
    tcp_backlog_accepted(child->tcp);
    if (peer)
    {
        *peer = (NanosSockAddr4){
            .family = NANOS_AF_INET,
            .port = lwip_htons(child->tcp->remote_port),
            .address = ip4_addr_get_u32(&child->tcp->remote_ip),
        };
    }

    *out = child;
    return 0;
}

int net_connect(NetSocket *socket, const NanosSockAddr4 *address)
{
    if (address->family != NANOS_AF_INET)
    {
        return -EAFNOSUPPORT;
    }

    if (!address->port || !address->address || is_listener(socket))
    {
        return -EINVAL;
    }

    if (socket->error)
    {
        return socket->error;
    }

    if (!net_ready())
    {
        return -EAGAIN;
    }

    ip_addr_t ip;
    ip4_addr_set_u32(&ip, address->address);
    const u16_t port = lwip_ntohs(address->port);

    if (socket->type == NANOS_SOCK_DGRAM)
    {
        const bool peer_changed = !socket->connected || socket->udp->remote_port != port || !ip_addr_eq(&socket->udp->remote_ip, &ip);
        err_t result = udp_connect(socket->udp, &ip, port);

        if (result == ERR_OK)
        {
            socket->connected = true;

            /* Only discard an old peer's queued datagram after reconnect succeeds. */
            if (peer_changed && socket->datagram)
            {
                pbuf_free(socket->datagram);
                socket->datagram = NULL;
            }
        }

        return socket_error(result);
    }

    if (socket->connecting)
    {
        /* A restarted connect must observe the original attempt for the same endpoint. */
        if (socket->tcp->remote_port != port || !ip_addr_eq(&socket->tcp->remote_ip, &ip))
        {
            return -EALREADY;
        }

        if (!socket->connected)
        {
            return -EINPROGRESS;
        }

        socket->connecting = false;
        return 0;
    }

    if (socket->connected)
    {
        return -EISCONN;
    }

    err_t result = tcp_connect(socket->tcp, &ip, port, tcp_established);
    socket->connecting = result == ERR_OK;
    return socket->connecting ? -EINPROGRESS : socket_error(result);
}

static intptr_t send_datagram(NetSocket *socket, const void *data, size_t length)
{
    /* With fragmentation disabled, the IPv4 and UDP headers must fit in the same packet. */
    const size_t max_payload = netif_default->mtu - IP_HLEN - UDP_HLEN;

    if (length > max_payload)
    {
        return -EMSGSIZE;
    }

    struct pbuf *packet = pbuf_alloc(PBUF_TRANSPORT, length, PBUF_RAM);

    if (packet == NULL)
    {
        return -ENOBUFS;
    }

    err_t result = length ? pbuf_take(packet, data, length) : ERR_OK;

    if (result == ERR_OK)
    {
        result = udp_send(socket->udp, packet);
    }

    /* udp_send() borrows the caller's reference even on success. */
    pbuf_free(packet);
    return result == ERR_OK ? (intptr_t)length : socket_error(result);
}

intptr_t net_send(NetSocket *socket, const void *data, size_t length)
{
    if (socket->error)
    {
        return socket->error;
    }

    if (!socket->connected)
    {
        return socket->connecting ? -EAGAIN : -ENOTCONN;
    }

    if (socket->type == NANOS_SOCK_DGRAM)
    {
        return send_datagram(socket, data, length);
    }

    if (!length)
    {
        return 0;
    }

    if (!tcp_writable(socket))
    {
        return -EAGAIN;
    }

    const u16_t count = LWIP_MIN(length, tcp_sndbuf(socket->tcp));
    err_t result = tcp_write(socket->tcp, data, count, TCP_WRITE_FLAG_COPY);

    /* A large write can need more than the remaining queue slots. Wait
     * for an ACK only when this socket has outstanding data. Otherwise
     * a shared pool shortage has no socket event to wake the sender. */
    if (result == ERR_MEM && tcp_sndqueuelen(socket->tcp))
    {
        socket->awaiting_ack = true;
        return -EAGAIN;
    }

    if (result != ERR_OK)
    {
        return socket_error(result);
    }

    /*
     * tcp_write() has copied these bytes into lwIP's queue. Retrying them
     * after a deferred tcp_output() would duplicate data in the stream.
     */
    tcp_output(socket->tcp);
    return count;
}

intptr_t net_recv(NetSocket *socket, void *data, size_t length)
{
    const bool tcp = socket->type == NANOS_SOCK_STREAM;

    if (is_listener(socket))
    {
        return -ENOTCONN;
    }

    if (tcp && !length)
    {
        return 0;
    }

    if (tcp && socket->stream.used)
    {
        const size_t count = LWIP_MIN(length, socket->stream.used);
        const size_t first = LWIP_MIN(count, TCP_WND - socket->stream.head);

        memcpy(data, socket->stream.bytes + socket->stream.head, first);

        if (count > first)
        {
            memcpy((uint8_t *)data + first, socket->stream.bytes, count - first);
        }

        socket->stream.head = (socket->stream.head + count) % TCP_WND;
        socket->stream.used -= count;

        if (socket->tcp)
        {
            tcp_recved(socket->tcp, count);
        }

        return count;
    }

    if (!tcp && socket->datagram)
    {
        /* A short UDP read consumes the entire datagram. */
        struct pbuf *packet = socket->datagram;
        const u16_t count = LWIP_MIN(length, packet->tot_len);

        if (count != 0)
        {
            copy_received_bytes(packet, data, count, 0);
        }

        socket->datagram = NULL;
        pbuf_free(packet);
        return count;
    }

    if (socket->error)
    {
        return socket->error;
    }

    if (!tcp && socket->udp->local_port)
    {
        return -EAGAIN;
    }

    if (!socket->connected && !socket->connecting)
    {
        return -ENOTCONN;
    }

    return socket->eof ? 0 : -EAGAIN;
}

void net_close(NetSocket *socket)
{
    if (socket->type == NANOS_SOCK_DGRAM)
    {
        udp_remove(socket->udp);

        if (socket->datagram)
        {
            pbuf_free(socket->datagram);
        }
    }
    else if (is_listener(socket))
    {
        /* Children already returned by accept are independently owned.
         * Abort only queued connections, releasing their backlog credit
         * before lwIP frees the listening PCB. */
        while (socket->pending)
        {
            NetSocket *child = socket->pending;
            unlink_pending(child);
            tcp_err(child->tcp, NULL);
            tcp_abort(child->tcp);
            memset(child, 0, sizeof(*child));
        }

        tcp_close(socket->tcp);
    }
    else if (socket->tcp)
    {
        /*
         * FIN and retransmissions can outlive this descriptor. Clear the
         * callback argument before reusing this slot for another connection.
         */
        tcp_arg(socket->tcp, NULL);
        tcp_err(socket->tcp, NULL);
        tcp_recv(socket->tcp, NULL);
        tcp_sent(socket->tcp, NULL);

        if (tcp_close(socket->tcp) != ERR_OK)
        {
            tcp_abort(socket->tcp);
        }
    }

    memset(socket, 0, sizeof(*socket));
}
