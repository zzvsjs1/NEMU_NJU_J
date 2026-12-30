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
        } stream;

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

static void tcp_failure(void *arg, err_t error)
{
    NetSocket *socket = arg;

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

    for (size_t i = 0; i < LENGTH(sockets); ++i)
    {
        NetSocket *socket = &sockets[i];

        if (socket->type)
        {
            continue;
        }

        if (tcp)
        {
            socket->tcp = tcp_new();

            if (!socket->tcp)
            {
                return -ENOBUFS;
            }

            tcp_arg(socket->tcp, socket);
            tcp_err(socket->tcp, tcp_failure);
            tcp_recv(socket->tcp, tcp_receive);
            tcp_sent(socket->tcp, tcp_acknowledged);
        }
        else
        {
            socket->udp = udp_new();

            if (!socket->udp)
            {
                return -ENOBUFS;
            }

            udp_recv(socket->udp, udp_receive, socket);
        }

        socket->type = type;
        *out = socket;
        return 0;
    }

    return -ENOBUFS;
}

int net_connect(NetSocket *socket, const NanosSockAddr4 *address)
{
    if (address->family != NANOS_AF_INET)
    {
        return -EAFNOSUPPORT;
    }

    if (!address->port || !address->address)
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
        const bool peer_changed = socket->connected && (socket->udp->remote_port != port || !ip_addr_eq(&socket->udp->remote_ip, &ip));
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
