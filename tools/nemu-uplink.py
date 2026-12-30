#!/usr/bin/env python3
"""Bridge one idle, unmanaged wired interface to a persistent NEMU TAP."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys


TAP_HELPER = Path(__file__).resolve().with_name("nemu-tap.sh")


def query(*args):
    return json.loads(subprocess.check_output(["ip", "-j", *args]))


def links():
    return {link["ifname"]: link for link in query("-d", "link", "show")}


def kind(link):
    return link.get("linkinfo", {}).get("info_kind")


def managed_by(name):
    # A DOWN device may still have a profile that takes it over at link-up.
    # Fail closed when a running manager's state cannot be established.
    if shutil.which("nmcli"):
        state = subprocess.run(["nmcli", "-g", "GENERAL.STATE", "device", "show", name],
                               text=True, capture_output=True)
        if state.returncode != 8 and (state.returncode or state.stdout.split()[:1] != ["10"]):
            return "NetworkManager (managed or unknown state)"
    elif Path("/run/NetworkManager").exists():
        return "cannot verify NetworkManager state without nmcli"

    if Path("/run/systemd/netif/state").exists():
        if not shutil.which("networkctl"):
            return "cannot verify systemd-networkd state without networkctl"

        state = subprocess.run(["networkctl", "--no-legend", "--no-pager", "--full", "list", name],
                               text=True, capture_output=True)
        if state.returncode or state.stdout.split()[-1:] != ["unmanaged"]:
            return "systemd-networkd (managed or unknown state)"

    return None


def configured(name, *, allow_link_local=False):
    # Linux can add IPv6 link-local addresses and routes when a port comes up.
    for interface in query("address", "show", "dev", name):
        for addr in interface["addr_info"]:
            if not (allow_link_local and addr["family"] == "inet6" and addr["scope"] == "link"):
                return "has an IP address"

    for family in ("-4", "-6"):
        for route in query(family, "route", "show", "table", "all", "dev", name):
            if allow_link_local and family == "-6" and route.get("protocol", "kernel") == "kernel":
                if route.get("type") == "multicast" or route.get("dst", "").startswith("fe80:"):
                    continue
            return "has a route"

    return None


def has_dependants(link, devices):
    # A veth peer is not a stacked interface like a VLAN or macvlan.
    return any(kind(other) != "veth" and
               (other.get("link") == link["ifname"] or other.get("link_index") == link["ifindex"])
               for other in devices.values())


def unavailable(link, devices):
    name = link["ifname"]
    if link.get("link_type") != "ether" or kind(link) not in (None, "veth"):
        return "not a wired Ethernet port"
    if "UP" in link["flags"] or link.get("master"):
        return "already up or attached to a master"

    # veth pairs can model a wired LAN in a private network namespace.
    if kind(link) == "veth":
        if "link_netnsid" in link:
            return "veth peer in another network namespace"
    else:
        base = Path("/sys/class/net") / name
        if not (base / "device").exists() or (base / "wireless").exists() or (base / "phy80211").exists():
            return "not a dedicated wired device"

    if has_dependants(link, devices):
        return "another interface depends on this port"

    return configured(name) or managed_by(name)


def marker(args):
    return f"nemu-uplink:{args.iface}:{args.bridge}:{args.tap}"


def identify_network(args):
    # The bridge alias survives a missing TAP or an unplugged USB adapter.
    # Never guess from port order, or choose between multiple matching bridges.
    matches = []
    for name, device in links().items():
        fields = device.get("ifalias", "").split(":")
        if kind(device) != "bridge" or len(fields) != 4 or fields[0] != "nemu-uplink" or fields[2] != name:
            continue

        _, iface, bridge, tap = fields
        if args.iface in (None, iface) and args.bridge in (None, bridge) and args.tap in (None, tap):
            matches.append((iface, bridge, tap))

    if not matches:
        raise ValueError("no matching NEMU bridge found")
    if len(matches) > 1:
        raise ValueError("multiple NEMU bridges found, select one with NEMU_BRIDGE or --bridge")

    args.iface, args.bridge, args.tap = matches[0]


def detach(args, bridge_index=None):
    devices = links()
    bridge = devices.get(args.bridge, {})
    if kind(bridge) != "bridge" or bridge.get("ifalias") != marker(args):
        raise ValueError(f"{args.bridge} is not the expected NEMU bridge")
    if bridge_index is not None and bridge["ifindex"] != bridge_index:
        raise ValueError(f"{args.bridge} was replaced, leaving it alone")

    ports = {name for name, link in devices.items() if link.get("master") == args.bridge}
    expected = {args.iface, args.tap}
    # A USB NIC can disappear before cleanup. Only touch an uplink that is
    # still on this bridge, never a newly plugged device reusing its name.
    # Allow retry after a partial teardown, including a missing TAP.
    if ports - expected or (args.tap in devices and args.tap not in ports):
        raise ValueError(f"unexpected bridge membership on {args.bridge}: {sorted(ports)}")

    for name in ports | {args.bridge}:
        if has_dependants(devices[name], devices):
            raise ValueError(f"refusing to remove network: another interface depends on {name}")

        reason = configured(name, allow_link_local=True)
        if reason:
            raise ValueError(f"refusing to remove network: {name} {reason}")

    # The TAP helper verifies its own alias and type. Remove it first so a
    # busy or replaced TAP cannot cause the physical port to be disconnected.
    if args.tap in ports:
        subprocess.run(["bash", TAP_HELPER, "down", args.bridge, args.tap], check=True)

    if args.iface in ports:
        subprocess.run(["ip", "link", "set", "dev", args.iface, "nomaster", "down"], check=True)

    subprocess.run(["ip", "link", "delete", "dev", args.bridge, "type", "bridge"], check=True)


def attach(args):
    devices = links()
    if args.iface not in devices:
        raise ValueError(f"unknown interface {args.iface}")
    if args.bridge in devices or args.tap in devices:
        raise ValueError("bridge and TAP names must both be unused")

    reason = unavailable(devices[args.iface], devices)
    if reason:
        raise ValueError(f"refusing to attach {args.iface}: {reason}")

    subprocess.run(["ip", "link", "add", "name", args.bridge, "type", "bridge"], check=True)
    created = links().get(args.bridge)
    if not created or kind(created) != "bridge":
        raise ValueError(f"{args.bridge} disappeared after creation")
    try:
        # This is a layer 2 path only. Avoid automatic IPv6 address generation
        # on the new bridge without modifying the physical NIC's settings.
        subprocess.run(["ip", "link", "set", "dev", args.bridge, "alias", marker(args), "addrgenmode", "none", "up"], check=True)
        subprocess.run(["bash", TAP_HELPER, "up", args.bridge, args.tap], stdout=sys.stderr, check=True)
        current = links()
        if current.get(args.iface, {}).get("ifindex") != devices[args.iface]["ifindex"] or unavailable(current[args.iface], current):
            raise ValueError(f"{args.iface} changed during setup")

        subprocess.run(["ip", "link", "set", "dev", args.iface, "master", args.bridge], check=True)
        subprocess.run(["ip", "link", "set", "dev", args.iface, "up"], check=True)
    except (OSError, ValueError, subprocess.CalledProcessError, KeyboardInterrupt):
        # If setting the alias itself failed, only the untouched empty bridge
        # observed immediately after creation can be safely removed.
        current = links()
        if current.get(args.bridge) == created and not any(link.get("master") == args.bridge for link in current.values()):
            subprocess.run(["ip", "link", "delete", "dev", args.bridge, "type", "bridge"], check=True)
        else:
            detach(args, created["ifindex"])
        raise

    return created["ifindex"]


def hold(args):
    # Keep only the network helper privileged. The pipe closes when the
    # launcher finishes, even if the sudo credential cache has expired.
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, signal.SIG_IGN)

    index = attach(args)
    try:
        print("ready", flush=True)
        sys.stdin.buffer.read(1)
    finally:
        detach(args, index)


def run(args):
    if os.environ.get("NEMU_NET", "tap") != "tap":
        raise ValueError("NEMU_UPLINK requires NEMU_NET=tap or an unset NEMU_NET")

    env = dict(os.environ, NEMU_NET="tap", NEMU_TAP=args.tap)
    devices = links()
    if args.bridge in devices or args.tap in devices:
        # A manually configured network belongs to the caller across runs.
        bridge = devices.get(args.bridge, {})
        tap = devices.get(args.tap, {})
        if (kind(bridge) != "bridge" or bridge.get("ifalias") != marker(args) or
                kind(tap) != "tun" or tap.get("ifalias") != f"nemu-tap:{args.bridge}:{args.tap}" or
                any(devices.get(port, {}).get("master") != args.bridge for port in (args.iface, args.tap)) or
                any("UP" not in devices[name]["flags"] for name in (args.bridge, args.iface, args.tap))):
            raise ValueError("existing network does not match the requested uplink, bridge and TAP")
        os.execvpe(args.command[0], args.command, env)

    command = [sys.executable, "-I", str(Path(__file__).resolve()), "hold", args.iface, "--bridge", args.bridge, "--tap", args.tap]
    if os.geteuid() != 0:
        command.insert(0, "sudo")

    # Wait for NEMU to release the TAP before closing the helper's stdin.
    child = None
    interrupted = 0

    def forward_signal(sig, _frame):
        nonlocal interrupted
        interrupted = sig
        if child is not None:
            child.send_signal(sig)

    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, forward_signal)

    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as helper:
        if helper.stdout.readline() != b"ready\n":
            raise ValueError("uplink setup failed, NEMU was not started")
        if not interrupted:
            child = subprocess.Popen(args.command, env=env)
            if interrupted:
                child.send_signal(interrupted)
            result = child.wait()
        else:
            result = -interrupted

    if helper.returncode:
        print(f"Network cleanup failed. Retry with make -C nemu net-down NEMU_BRIDGE={args.bridge}", file=sys.stderr)
        result = result or 1

    return 128 - result if result < 0 else result


def status(args):
    devices = links()
    ports = [name for name, link in devices.items() if link.get("master") == args.bridge and name != args.tap]
    for name in [args.bridge, args.tap, *ports]:
        if name not in devices:
            print(f"{name}: missing")
            continue

        link = devices[name]
        state = "UP" if "UP" in link["flags"] else "DOWN"
        print(f"{name}: {kind(link) or link['link_type']} {state} operstate={link.get('operstate', 'UNKNOWN')} "
              f"master={link.get('master', '-')} alias={link.get('ifalias', '-')}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("list", help="show candidate ports and reasons for exclusion")
    for action in ("status", "attach", "detach", "run", "hold"):
        command = commands.add_parser(action)
        if action == "detach":
            command.add_argument("iface", metavar="IFACE", nargs="?")
        elif action != "status":
            command.add_argument("iface", metavar="IFACE")
        command.add_argument("--bridge", default=None if action == "detach" else "br-nemu")
        command.add_argument("--tap", default=None if action == "detach" else "nemu0")
        if action == "run":
            command.add_argument("command", nargs="+")

    args = parser.parse_args()
    if args.action != "run":
        os.environ.update(LC_ALL="C", SYSTEMD_COLORS="0")

    if args.action == "list":
        devices = links()
        for name, link in devices.items():
            print(f"{name}: {unavailable(link, devices) or 'available'}")
        return

    if args.action in ("attach", "detach", "hold") and os.geteuid() != 0:
        parser.error("network configuration requires sudo")
    if args.action == "detach":
        identify_network(args)

    names = [args.bridge, args.tap]
    if args.action != "status":
        names.append(args.iface)

    if len(set(names)) != len(names) or not all(re.fullmatch(r"[a-zA-Z0-9_][a-zA-Z0-9_.-]{0,14}", n) for n in names):
        parser.error("expected distinct interface names of at most 15 characters, without kernel templates")

    if args.action == "run":
        return run(args)
    if args.action == "attach":
        attach(args)
        print(f"Run NEMU as the TAP owner with NEMU_NET=tap NEMU_TAP={args.tap}")
    else:
        {"status": status, "detach": detach, "hold": hold}[args.action](args)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"nemu-uplink: {error}")
