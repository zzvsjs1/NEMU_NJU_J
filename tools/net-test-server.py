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


def answer_dns(sock):
    """Answer the two single-question IPv4 lookups used by the kernel test."""
    query, peer = sock.recvfrom(512)

    if len(query) < 12 or query[4:12] != struct.pack("!4H", 1, 0, 0, 0):
        return

    question = query[12:]
    query_type_and_class = struct.pack("!HH", 1, 1)  # A, IN

    if question == b"\x07gateway\x04test\x00" + query_type_and_class:
        # The answer's name is a pointer back to the question.
        # A zero TTL prevents the guest from relying on a second cache lookup.
        record = struct.pack("!HHHIH", 0xC00C, 1, 1, 0, 4) + socket.inet_aton("10.0.2.2")
        header = struct.pack("!5H", 0x8180, 1, 1, 0, 0)
    elif question == b"\x07missing\x04test\x00" + query_type_and_class:
        record = b""
        header = struct.pack("!5H", 0x8183, 1, 0, 0, 0)  # NXDOMAIN
    else:
        return

    sock.sendto(query[:2] + header + question + record, peer)


def echo_datagram(sock, report):
    data, peer = sock.recvfrom(1500)

    if report:
        print(f"UDP {data.hex()}", file=report, flush=True)

    sock.sendto(data, peer)


def receive_request(connection):
    request = bytearray()
    while len(request) < len(TCP_REQUEST):
        chunk = connection.recv(len(TCP_REQUEST) - len(request))
        if not chunk:
            raise RuntimeError("guest closed before the complete TCP request")

        request.extend(chunk)

    if request != TCP_REQUEST:
        raise RuntimeError("corrupt TCP request")

    return request


def exchange_stream(listener, report):
    connection, _ = listener.accept()

    with connection:
        connection.settimeout(15)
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
        ready.register(dns, selectors.EVENT_READ, answer_dns)
        ready.register(udp, selectors.EVENT_READ, partial(echo_datagram, report=args.report))
        ready.register(tcp, selectors.EVENT_READ, partial(exchange_stream, report=args.report))

        print(tcp.getsockname()[1], dns.getsockname()[1], flush=True)

        while True:
            for key, _ in ready.select():
                key.data(key.fileobj)


if __name__ == "__main__":
    main()
