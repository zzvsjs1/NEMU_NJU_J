#!/usr/bin/env bash
# Give an unprivileged NEMU process one port on an existing Linux bridge.
# The caller manages the bridge, its uplinks, addresses and routes.
set -euo pipefail

case "${1:-}:$#" in
    up:3|up:4|down:3) ;;
    *)
        printf 'Usage: %s up BRIDGE TAP [OWNER_UID]\n       %s down BRIDGE TAP\n' "$0" "$0" >&2
        exit 2
        ;;
esac

action=$1
bridge=$2
tap=$3
marker="nemu-tap:$bridge:$tap"
owner=${4-${SUDO_UID:-$UID}}

# Reject kernel name templates and truncation. The exact names identify the
# port both when rolling back and when removing it in a later invocation.
for name in "$bridge" "$tap"; do
    if [[ ! $name =~ ^[a-zA-Z0-9_][a-zA-Z0-9_.-]{0,14}$ ]]; then
        printf 'Invalid interface name %q\n' "$name" >&2
        exit 2
    fi
done

if [[ $action == up ]] && { [[ ! $owner =~ ^[0-9]{1,10}$ ]] || (( 10#$owner >= 4294967295 )); }; then
    printf 'Invalid TAP owner UID %q\n' "$owner" >&2
    exit 2
fi

# Query the current network namespace via netlink. A mounted sysfs may
# still describe the host when this helper runs in a private namespace.
ip -j -d link show | python3 -I -c '
import json, sys

action, bridge, tap, marker = sys.argv[1:]
links = {link["ifname"]: link for link in json.load(sys.stdin)}
master = links.get(bridge, {})
if master.get("linkinfo", {}).get("info_kind") != "bridge":
    sys.exit(f"{bridge} is not an existing Linux bridge")

if action == "up":
    if "UP" not in master["flags"]:
        sys.exit(f"Bridge {bridge} is down")
    if tap in links:
        sys.exit(f"Refusing to overwrite existing interface {tap}")
else:
    port = links.get(tap, {})
    info = port.get("linkinfo", {})
    if (port.get("master") != bridge or port.get("ifalias") != marker or
            info.get("info_kind") != "tun" or info.get("info_data", {}).get("type") != "tap"):
        sys.exit(f"Refusing to remove {tap}: expected a managed NEMU TAP on {bridge}")
' "$action" "$bridge" "$tap" "$marker"

if [[ $action == down ]]; then
    ip tuntap del dev "$tap" mode tap
    exit 0
fi

ip tuntap add dev "$tap" mode tap user "$owner"
trap 'ip tuntap del dev "$tap" mode tap' EXIT
ip link set dev "$tap" alias "$marker" master "$bridge" up
trap - EXIT
printf 'Attached %s to %s for UID %s\n' "$tap" "$bridge" "$owner"
