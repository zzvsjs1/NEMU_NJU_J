#include "../../src/device/net-slirp.h"
#include <arpa/inet.h>
#include <cassert>
#include <chrono>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <unistd.h>

static int reserve_port(int type, sockaddr_in &address)
{
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int fd = socket(AF_INET, type, 0);
    assert(fd >= 0);
    auto *addr = reinterpret_cast<sockaddr *>(&address);
    socklen_t size = sizeof(address);
    assert(bind(fd, addr, size) == 0);
    assert(getsockname(fd, addr, &size) == 0);
    return fd;
}

static bool received_syn;
static bool received_datagram;

static void receive(const uint8_t *frame, size_t length)
{
    // Ignore the ARP reply and check the forwarded IPv4 packets at the NIC.
    if (length < 34 || frame[12] != 0x08 || frame[13] != 0x00)
    {
        return;
    }

    const uint8_t *ip = frame + 14;
    const uint8_t guest[] = {10, 0, 2, 15};
    assert(ip[0] == 0x45 && std::memcmp(ip + 16, guest, sizeof(guest)) == 0);
    const uint8_t *transport = ip + 20;

    if (ip[9] == IPPROTO_TCP)
    {
        assert(length >= 54 && transport[2] == 0 && transport[3] == 1);
        received_syn = transport[13] & 0x02;
    }
    else if (ip[9] == IPPROTO_UDP)
    {
        assert(length >= 46 && transport[2] == 0xff && transport[3] == 0xff);
        received_datagram = std::memcmp(transport + 8, "NEMU", 4) == 0;
    }
}

int main()
{
    for (const char *invalid : {"sctp:12345:80", "tcp:0:80", "udp:65536:53", "tcp::80", "tcp:+1:80",
                                "tcp:12345:0", "udp:12345:65536", "tcp:12345:80x", "tcp:12345:80,", ",udp:12345:53",
                                "udp:12345:53,udp:12345:54", "tcp:12345:80, udp:5353:53"})
    {
        assert(!net_slirp::init(receive, false, invalid));
    }

    sockaddr_in tcp = {}, udp = {};
    const int tcp_reservation = reserve_port(SOCK_STREAM, tcp);
    const int udp_reservation = reserve_port(SOCK_DGRAM, udp);
    const std::string rules = "tcp:" + std::to_string(ntohs(tcp.sin_port)) + ":1,udp:" + std::to_string(ntohs(udp.sin_port)) + ":65535";

    // A conflict on the second rule must also release the first listener.
    assert(close(tcp_reservation) == 0);
    assert(!net_slirp::init(receive, false, rules.c_str()));
    assert(close(udp_reservation) == 0);
    assert(net_slirp::init(receive, false, rules.c_str()));

    // Teach libslirp the guest's MAC with a request for the gateway's MAC.
    const uint8_t arp[60] = {
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 2, 15, 0x08, 0x06,
        0, 1, 0x08, 0, 6, 4, 0, 1,
        2, 0, 0, 0, 2, 15, 10, 0, 2, 15,
        0, 0, 0, 0, 0, 0, 10, 0, 2, 2,
    };
    net_slirp::input(arp, sizeof(arp));

    const int stream = socket(AF_INET, SOCK_STREAM, 0);
    const int datagram = socket(AF_INET, SOCK_DGRAM, 0);
    assert(stream >= 0 && datagram >= 0);
    assert(connect(stream, reinterpret_cast<sockaddr *>(&tcp), sizeof(tcp)) == 0);
    assert(sendto(datagram, "NEMU", 4, 0, reinterpret_cast<sockaddr *>(&udp), sizeof(udp)) == 4);

    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(1);
    while ((!received_syn || !received_datagram) && steady_clock::now() < deadline)
    {
        net_slirp::update();
    }

    assert(received_syn && received_datagram);
    assert(close(stream) == 0);
    assert(close(datagram) == 0);
}
