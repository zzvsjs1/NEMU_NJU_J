#!/usr/bin/env python3
"""One Navy boot on the isolated TAP test LAN, with a single DHCP lease."""

import argparse
import json
import runpy
import socket
import struct
import subprocess
from contextlib import ExitStack
from pathlib import Path


SERVER = "192.0.2.1"
GUEST = "192.0.2.15"
COOKIE = bytes.fromhex("63825363")
DISCOVER, OFFER, REQUEST, ACK = 1, 2, 3, 5
receive_request = runpy.run_path(str(Path(__file__).with_name("net-test-server.py")))["receive_request"]


def dhcp_options(data):
    """Decode the client's option list, including padding and the end marker."""
    options = {}
    pos = 0
    while pos < len(data):
        code = data[pos]
        pos += 1
        if code == 0:
            continue
        if code == 255:
            return options
        if pos == len(data) or pos + 1 + data[pos] > len(data):
            break
        length = data[pos]
        pos += 1
        options[code] = data[pos:pos + length]
        pos += length

    raise ValueError("incomplete DHCP option list")


def lease(sock, mac):
    server = socket.inet_aton(SERVER)
    guest = socket.inet_aton(GUEST)
    offered = None
    while True:
        packet, source = sock.recvfrom(1500)
        # Direct BOOTREQUEST for Ethernet, six-byte hardware address, no relay.
        if source[1] != 68 or packet[:4] != b"\x01\x01\x06\x00" or packet[236:240] != COOKIE:
            continue
        if packet[28:34] != mac:
            raise RuntimeError(f"unexpected DHCP client {packet[28:34].hex(':')}")

        xid = packet[4:8]
        options = dhcp_options(packet[240:])
        if options.get(53) == bytes([DISCOVER]):
            offered = xid
            response = OFFER
        elif options.get(53) == bytes([REQUEST]):
            if xid != offered or options.get(50) != guest or options.get(54) != server:
                raise RuntimeError("DHCP request does not match the offer")
            response = ACK
        else:
            continue

        # Preserve the transaction ID, broadcast flag and hardware address.
        # The guest does not own the offered IP until it has processed the ACK.
        reply = bytearray(236)
        reply[0:8] = b"\x02\x01\x06\x00" + xid
        reply[10:12] = packet[10:12]
        reply[16:20] = guest
        reply[28:34] = mac
        reply += COOKIE + bytes([53, 1, response, 54, 4]) + server
        reply += bytes([51, 4]) + struct.pack("!I", 3600)
        reply += bytes([1, 4]) + socket.inet_aton("255.255.255.0")
        reply += bytes([3, 4]) + server + bytes([6, 4]) + server + bytes([255])
        sock.sendto(reply.ljust(300, b"\0"), ("255.255.255.255", 68))
        if response == ACK:
            return


def echo_datagram(sock, interface, mac, report):
    payload, peer = sock.recvfrom(1500)
    if peer[0] != GUEST or payload != b"navy\0udp\0":
        raise RuntimeError(f"unexpected UDP datagram from {peer}")

    # The first outbound packet proves the client has finished DHCP and ACD.
    # Withhold its reply so Navy stays alive to answer an inbound echo request.
    subprocess.run(
        ["ping", "-n", "-I", interface, "-c", "1", "-W", "4", GUEST],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    neighbours = json.loads(subprocess.check_output(["ip", "-j", "neigh", "show", "to", GUEST, "dev", interface]))
    if len(neighbours) != 1 or neighbours[0].get("lladdr") != mac.hex(":"):
        raise RuntimeError(f"unexpected ARP entry for {GUEST}: {neighbours}")

    print("ARP", GUEST, mac.hex(":"), file=report)
    print("ICMP", GUEST, file=report)
    print("UDP", payload.hex(), file=report, flush=True)
    sock.sendto(payload, peer)


def exchange_stream(listener, report):
    connection, peer = listener.accept()
    with connection:
        if peer[0] != GUEST:
            raise RuntimeError(f"unexpected TCP connection from {peer}")

        connection.settimeout(15)
        request = receive_request(connection)
        connection.sendall(b"first part")
        if connection.recv(1) != b"+":
            raise RuntimeError("unexpected TCP acknowledgement")
        connection.sendall(request)
        print("TCP", len(request), file=report, flush=True)
        connection.sendall(b"second part")


def check_guest_server(udp, interface, report):
    # UDP commands identify the guest's bound port and order the handshakes.
    # In particular, B cannot start until Navy has observed A in the queue.
    endpoint = (GUEST, udp.getsockname()[1])
    command, source = udp.recvfrom(16)
    if command != b"U" or source[0] != GUEST or source == endpoint:
        raise RuntimeError(f"unexpected UDP trigger from {source}")
    udp.sendto(b"U", endpoint)

    with ExitStack() as clients:
        def connect(tag):
            command, sender = udp.recvfrom(16)
            if command != tag or sender != endpoint:
                raise RuntimeError(f"expected {tag!r} from {endpoint}, got {command!r} from {sender}")

            stream = clients.enter_context(socket.socket(socket.AF_INET, socket.SOCK_STREAM))
            stream.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, interface.encode() + b"\0")
            stream.settimeout(10)
            stream.connect(endpoint)
            if tag in (b"W", b"A", b"B"):
                stream.sendall(tag)
                stream.shutdown(socket.SHUT_WR)
            return stream

        waiting = connect(b"W")
        reset = connect(b"R")
        if udp.recvfrom(16) != (b"X", endpoint):
            raise RuntimeError("guest did not observe the pending connection")
        # Close abortively only after Navy confirms that the child is queued.
        reset.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        reset.close()
        udp.sendto(b"X", endpoint)

        first = connect(b"A")
        second = connect(b"B")
        ports = struct.pack("!HH", first.getsockname()[1], second.getsockname()[1])
        udp.sendto(ports, endpoint)

        # Closing the listening descriptor must discard D while preserving
        # the accepted streams, even after their clients have sent FIN.
        discarded = connect(b"D")
        try:
            if discarded.recv(1):
                raise RuntimeError("received data from an unaccepted connection")
        except ConnectionResetError:
            pass

        for stream, tag in ((waiting, b"W"), (first, b"A"), (second, b"B")):
            if stream.recv(1) != tag or stream.recv(1) != b"":
                raise RuntimeError(f"unexpected Navy server response on {tag!r}")

        print("SERVER", endpoint[1], "W A B", file=report, flush=True)
        udp.sendto(b"+", endpoint)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--interface", required=True)
    parser.add_argument("--mac", required=True)
    parser.add_argument("--port", default=18080, type=int)
    parser.add_argument("--report", required=True, type=Path)
    args = parser.parse_args()
    if not args.interface or not 0 <= args.port <= 65535:
        parser.error("expected a non-empty test interface and a valid port number")
    try:
        mac = bytes.fromhex(args.mac.replace(":", ""))
    except ValueError:
        parser.error("invalid client MAC address")

    if len(mac) != 6 or mac[0] & 1 or not any(mac):
        parser.error("expected a six-byte unicast MAC address")

    # Constrain every socket, including DHCP broadcasts, to the private peer.
    with (
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as dhcp,
        socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp,
        socket.socket(socket.AF_INET, socket.SOCK_STREAM) as tcp,
        args.report.open("w") as report,
    ):
        for sock in (dhcp, udp, tcp):
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, args.interface.encode() + b"\0")
        dhcp.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        dhcp.bind(("", 67))
        tcp.bind((SERVER, args.port))
        udp.bind(tcp.getsockname())
        tcp.listen()
        print(tcp.getsockname()[1], flush=True)

        lease(dhcp, mac)
        print("DHCP", GUEST, mac.hex(":"), file=report, flush=True)
        echo_datagram(udp, args.interface, mac, report)
        for _ in range(3):
            exchange_stream(tcp, report)
        check_guest_server(udp, args.interface, report)


if __name__ == "__main__":
    main()
