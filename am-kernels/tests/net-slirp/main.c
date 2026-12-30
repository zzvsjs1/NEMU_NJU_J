#include <am.h>
#include <klib.h>
#include <klib-macros.h>
#include <nemu.h>

/*
 * The Ethernet header puts some IPv4 addresses at unaligned offsets.
 * Byte arrays keep the wire layout independent of the guest ABI and byte order.
 */
typedef struct
{
    uint8_t dst[6];
    uint8_t src[6];
    uint8_t format[8]; // EtherType, hardware type, protocol type and address lengths
    uint8_t opcode[2];
    uint8_t sender_mac[6];
    uint8_t sender_ip[4];
    uint8_t target_mac[6];
    uint8_t target_ip[4];
} ArpFrame;

static_assert(sizeof(ArpFrame) == 42);

#define IP_BYTES(ip) \
    { \
        (uint8_t)((ip) >> 24), (uint8_t)((ip) >> 16), (uint8_t)((ip) >> 8), (uint8_t)(ip) \
    }

static ArpFrame request = {
    .dst = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
    .format = {0x08, 0x06, 0, 1, 0x08, 0, 6, 4},
    .opcode = {0, 1},
    .sender_ip = IP_BYTES(NEMU_NET_GUEST_IP),
    .target_ip = IP_BYTES(NEMU_NET_GATEWAY),
};

static void check_reply(const ArpFrame *reply)
{
    static const uint8_t zero_mac[6] = {};

    // A reply must identify the gateway as the sender and this guest as the target.
    assert(memcmp(reply->format, request.format, sizeof(reply->format)) == 0);
    assert(reply->opcode[0] == 0 && reply->opcode[1] == 2);
    assert(memcmp(reply->dst, request.src, sizeof(reply->dst)) == 0);
    assert(memcmp(reply->target_mac, request.sender_mac, sizeof(reply->target_mac)) == 0);
    assert(memcmp(reply->target_ip, request.sender_ip, sizeof(reply->target_ip)) == 0);
    assert(memcmp(reply->sender_ip, request.target_ip, sizeof(reply->sender_ip)) == 0);

    // The Ethernet and ARP senders must agree on a non-zero unicast address.
    assert(memcmp(reply->src, reply->sender_mac, sizeof(reply->src)) == 0);
    assert((reply->src[0] & 1) == 0);
    assert(memcmp(reply->src, zero_mac, sizeof(reply->src)) != 0);
    assert(memcmp(reply->src, request.src, sizeof(reply->src)) != 0);
}

static void query_gateway(ArpFrame *reply)
{
    static uint8_t rx[NEMU_NET_CAPACITY + 2];
    const uint64_t timeout_us = 2000000;
    AM_NET_STATUS_T status = io_read(AM_NET_STATUS);

    assert(status.rx_len == 0 && status.tx_len >= (int)sizeof(request));
    io_write(AM_NET_TX, RANGE(&request, &request + 1));

    const uint64_t start = io_read(AM_TIMER_UPTIME).us;

    do
    {
        status = io_read(AM_NET_STATUS);
        panic_on(io_read(AM_TIMER_UPTIME).us - start >= timeout_us, "ARP reply timed out");
    } while (!status.rx_len);

    // Accept Ethernet padding. A short read must preserve the complete reply.
    const int length = status.rx_len;
    assert(length >= (int)sizeof(*reply) && length <= NEMU_NET_CAPACITY);

    memset(rx, 0xa5, sizeof(rx));
    io_write(AM_NET_RX, RANGE(rx + 1, rx + length));
    assert(io_read(AM_NET_STATUS).rx_len == length);

    for (size_t i = 0; i < sizeof(rx); ++i)
    {
        assert(rx[i] == 0xa5);
    }

    io_write(AM_NET_RX, RANGE(rx + 1, rx + 1 + NEMU_NET_CAPACITY));
    assert(rx[0] == 0xa5 && rx[length + 1] == 0xa5);
    assert(io_read(AM_NET_STATUS).rx_len == 0);

    memcpy(reply, rx + 1, sizeof(*reply));
    check_reply(reply);
}

int main(const char *args)
{
    assert(ioe_init());
    assert(io_read(AM_NET_CONFIG).present);
    const AM_NET_MAC_T station = io_read(AM_NET_MAC);
    memcpy(request.src, station.addr, sizeof(request.src));
    memcpy(request.sender_mac, station.addr, sizeof(request.sender_mac));
    assert((request.src[0] & 3) == 2); // Locally administered unicast.

    ArpFrame first;
    ArpFrame second;
    query_gateway(&first);
    query_gateway(&second);
    assert(memcmp(first.sender_mac, second.sender_mac, sizeof(first.sender_mac)) == 0);

    const uint8_t *ip = first.sender_ip;
    const uint8_t *mac = first.sender_mac;

    printf("ARP gateway %d.%d.%d.%d is %02x:%02x:%02x:%02x:%02x:%02x\n", ip[0], ip[1], ip[2], ip[3], mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    printf("NET SLIRP ARP PASS\n");
    return 0;
}
