#!/usr/bin/env python3
"""Short-lived local DNS, UDP and TCP peers for Nanos-lite and Navy tests."""

import argparse
import selectors
import socket
import struct
from functools import partial


# The payload exceeds the guest's TCP window and includes every byte value.
TCP_REQUEST = bytes(range(256)) * 24


def local_pair(port=0):
    """Reserve the same local IPv4 port for TCP and UDP."""
    for _ in range(16):
        tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        tcp.bind(("127.0.0.1", port))

        # The kernel chooses a free TCP port independently of the UDP port
        # space. Retry only when the caller requested an ephemeral port.
        try:
            udp.bind(tcp.getsockname())
        except OSError:
            tcp.close()
            udp.close()

            if port:
                raise

            continue

        return tcp, udp

    raise RuntimeError("could not reserve a local TCP/UDP port")


def send_dns_reply(sock, request, address):
    query, peer = request
    if address is None:
        record = b""
        header = struct.pack("!5H", 0x8183, 1, 0, 0, 0)  # NXDOMAIN
    else:
        # Point back to the question and use a zero TTL to require a fresh lookup.
        record = struct.pack("!HHHIH", 0xC00C, 1, 1, 0, 4) + socket.inet_aton(address)
        header = struct.pack("!5H", 0x8180, 1, 1, 0, 0)

    sock.sendto(query[:2] + header + query[12:] + record, peer)


def answer_dns(sock, pending, report):
    """Serve only single-label names under .test, for one IPv4 question."""
    request = sock.recvfrom(512)
    query, _ = request
    if len(query) < 13 or query[4:12] != struct.pack("!4H", 1, 0, 0, 0):
        return

    end = 13 + query[12]
    if query[end:] != b"\x04test\x00" + struct.pack("!HH", 1, 1):  # A, IN
        return

    label = query[13:end]
    if label in (b"gateway", b"missing"):
        send_dns_reply(sock, request, "10.0.2.2" if label == b"gateway" else None)
    elif label in (b"abandon", b"delayed", b"reject"):
        # Retransmissions replace the same request. The negative reply tells
        # Navy that both other threads have reached the resolver.
        pending[label] = request
        if len(pending) == 3:
            send_dns_reply(sock, pending.pop(b"reject"), None)
    elif label == b"release" and b"abandon" in pending and b"delayed" in pending:
        if report:
            print("DNS CANCEL NXDOMAIN OK", file=report, flush=True)

        send_dns_reply(sock, pending.pop(b"abandon"), "192.0.2.2")
        send_dns_reply(sock, pending.pop(b"delayed"), "10.0.2.2")
        send_dns_reply(sock, request, "192.0.2.1")


def echo_datagram(sock, report):
    data, peer = sock.recvfrom(1500)

    if report:
        print(f"UDP {data.hex()}", file=report, flush=True)

    sock.sendto(data, peer)


def receive_request(connection, tag=0):
    request = bytearray()
    while len(request) < len(TCP_REQUEST):
        chunk = connection.recv(len(TCP_REQUEST) - len(request))
        if not chunk:
            raise RuntimeError("guest closed before the complete TCP request")

        request.extend(chunk)

    expected = bytes(value ^ tag for value in TCP_REQUEST) if tag else TCP_REQUEST
    if request != expected:
        raise RuntimeError("corrupt TCP request")

    return request


def exchange_stream(listener, report):
    connection, _ = listener.accept()

    with connection:
        connection.settimeout(15)
        # Ordinary clients start with a zero byte. Threaded clients start
        # with A or B and the two streams may arrive in either order.
        tag = connection.recv(1, socket.MSG_PEEK)
        if tag in (b"A", b"B"):
            request = receive_request(connection, tag[0])
            other, _ = listener.accept()
            with other:
                other.settimeout(15)
                second = receive_request(other, ord("B") if tag == b"A" else ord("A"))

                # No stream can finish before both requests have arrived.
                if report:
                    print(f"TCP PAIR {len(request)} {len(second)}", file=report, flush=True)

                connection.sendall(request)
                other.sendall(second)
            return

        request = receive_request(connection)
        connection.sendall(b"first part")

        # Require a guest acknowledgement instead of timing two write calls.
        acknowledgement = connection.recv(1)
        if acknowledgement not in (b"+", b">"):
            raise RuntimeError("unexpected TCP acknowledgement")

        connection.sendall(request)

        # Record a validated exchange before the guest can observe EOF and halt.
        if report:
            print(f"TCP {len(request)}", file=report, flush=True)

        connection.sendall(b"second part")
        if acknowledgement == b">":
            # TCP FIN ends only our sending direction. The kernel probe
            # fills its own send window after it observes the EOF.
            connection.shutdown(socket.SHUT_WR)
            receive_request(connection)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=0, help="local TCP and UDP port, default ephemeral")
    parser.add_argument("--report", type=argparse.FileType("a"), help="append UDP payloads and validated TCP lengths")
    args = parser.parse_args()

    if not 0 <= args.port <= 65535:
        parser.error("expected a port from 0 to 65535")

    tcp, udp = local_pair(args.port)

    # Hold the TCP port unlistened so the guest can test connection refusal.
    reserved, dns = local_pair()

    with tcp, udp, reserved, dns, selectors.DefaultSelector() as ready:
        tcp.listen()
        # Bound the second accept if a threaded guest starts just one stream.
        tcp.settimeout(15)
        ready.register(dns, selectors.EVENT_READ, partial(answer_dns, pending={}, report=args.report))
        ready.register(udp, selectors.EVENT_READ, partial(echo_datagram, report=args.report))
        ready.register(tcp, selectors.EVENT_READ, partial(exchange_stream, report=args.report))

        print(tcp.getsockname()[1], dns.getsockname()[1], flush=True)

        while True:
            for key, _ in ready.select():
                key.data(key.fileobj)


if __name__ == "__main__":
    main()
