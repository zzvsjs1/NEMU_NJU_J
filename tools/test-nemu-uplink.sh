#!/usr/bin/env bash
# Only the private namespace below receives interfaces or address changes.
set -euo pipefail

helper=$(dirname -- "${BASH_SOURCE[0]}")/nemu-uplink.py
unshare --user --map-root-user --net bash -s -- "$helper" <<'TEST'
set -euo pipefail
helper=$1
unset SUDO_UID NEMU_TAP NEMU_BRIDGE IFACE NEMU_UPLINK NEMU_NET
nemu=$(cd "$(dirname -- "$helper")/../nemu" && pwd)

# Host management daemons cannot see the simulated LAN. Give the helper
# deterministic manager reports, including a managed-device rejection.
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
export REAL_IP=$(command -v ip)
cat >"$work/nmcli" <<'MOCK'
#!/usr/bin/env bash
echo "${MOCK_STATE:-10 (unmanaged)}"
MOCK
cat >"$work/networkctl" <<'MOCK'
#!/usr/bin/env bash
echo "2 eth1 ether off unmanaged"
MOCK
cat >"$work/ip" <<'MOCK'
#!/usr/bin/env bash
if [[ $* == "${FAIL_STEP:-}" ]]; then
    exit 1
fi
exec "$REAL_IP" "$@"
MOCK
chmod +x "$work"/{nmcli,networkctl,ip}
export PATH="$work:$PATH"

uplink() {
    python3 "$helper" "$@"
}

reject() {
    if uplink "$@" 2>/dev/null; then
        printf 'Unexpected success running nemu-uplink.py %s\n' "$*" >&2
        exit 1
    fi
}

check_restored() {
    ip -j link show | python3 -c '
import json, sys
links = {item["ifname"]: item for item in json.load(sys.stdin)}
assert set(links) == {"lo", "eth1", "peer", "foreign"}
assert "UP" not in links["eth1"]["flags"] and "master" not in links["eth1"]
assert "UP" in links["foreign"]["flags"]
'
}

ip link add eth1 type veth peer name peer
ip link add foreign type bridge
ip link set foreign up
make -s -C "$nemu" net-list | grep -Fx 'eth1: available'
make -s -C "$nemu" net-status | grep -Fx 'br-nemu: missing'
reject attach lo
reject attach missing
reject attach eth1 --bridge foreign
reject attach eth1 --tap peer
reject attach eth1 --tap 'tap%d'
reject attach eth1 --tap br-nemu
MOCK_STATE='30 (disconnected)' reject attach eth1
ip link set eth1 up
reject attach eth1
ip link set eth1 down
ip addr add 192.0.2.1/24 dev eth1
reject attach eth1
ip addr del 192.0.2.1/24 dev eth1
ip link set eth1 master foreign
reject attach eth1
ip link set eth1 nomaster
check_restored

# Exercise rollback both before and after attaching the simulated uplink.
FAIL_STEP='link set dev nemu0 alias nemu-tap:br-nemu:nemu0 master br-nemu up' reject attach eth1
check_restored
FAIL_STEP='link set dev eth1 up' reject attach eth1
check_restored

uplink attach eth1
uplink status | grep -F 'eth1: veth UP'
ip -j -d link show | python3 -c '
import json, sys
links = {item["ifname"]: item for item in json.load(sys.stdin)}
assert links["br-nemu"]["linkinfo"]["info_kind"] == "bridge"
assert links["nemu0"]["linkinfo"]["info_data"]["type"] == "tap"
for name in ("eth1", "nemu0"):
    assert links[name]["master"] == "br-nemu" and "UP" in links[name]["flags"]
'
reject attach eth1
reject detach peer
reject detach eth1 --bridge foreign
ip link set peer master br-nemu
reject detach eth1
ip link set peer nomaster
ip addr add 192.0.2.1/24 dev br-nemu
reject detach eth1
ip addr del 192.0.2.1/24 dev br-nemu
ip link set br-nemu alias foreign
reject detach eth1
ip link set br-nemu alias nemu-uplink:eth1:br-nemu:nemu0
ip link set nemu0 alias foreign
reject detach eth1
ip link set nemu0 alias nemu-tap:br-nemu:nemu0
FAIL_STEP='link set dev eth1 nomaster down' reject detach eth1
uplink detach eth1
check_restored

make -s -C "$nemu" net-up IFACE=eth1 NEMU_BRIDGE=custom NEMU_TAP=tap1
make -s -C "$nemu" net-status NEMU_BRIDGE=custom NEMU_TAP=tap1 | grep -F 'tap1: tun UP'
make -s -C "$nemu" net-down IFACE=eth1 NEMU_BRIDGE=custom NEMU_TAP=tap1
check_restored

# Use the real Make entry points with a small process in place of the
# emulator, without touching the developer's selected ISA or build tree.
mkdir -p "$work/nemu"/{scripts,tools,src}
ln -s "$nemu/Makefile" "$work/nemu/"
ln -s "$nemu/scripts/native.mk" "$work/nemu/scripts/"
ln -s "$nemu/../tools" "$work/tools"
touch "$work/nemu"/{scripts/{config,git,build}.mk,tools/difftest.mk,src/nemu-main.c}
mkdir -p "$work/nemu/include/config"
printf '%s\n' CONFIG_DEVICE=y CONFIG_HAS_NET=y CONFIG_TARGET_NATIVE_ELF=y > "$work/nemu/include/config/auto.conf"
cat >"$work/guest" <<'GUEST'
#!/usr/bin/env bash
set -eu
[[ $NEMU_NET == tap && $NEMU_TAP == "${1:-nemu0}" && $2 == -b ]]
ip link show dev "$NEMU_TAP" | grep -q "master ${NEMU_BRIDGE:-br-nemu} "
case ${3:-} in
    fail) exit 42 ;;
    interrupt) kill -TERM "$PPID"; exec sleep 10 ;;
    ctrl-c) kill -INT "$PPID"; exec sleep 10 ;;
esac
GUEST
chmod +x "$work/guest"
run_guest() {
    make -s -C "$work/nemu" NEMU_HOME="$work/nemu" BINARY="$work/guest" run NEMU_UPLINK=eth1 "$@"
}

make -s -C "$nemu" net-up eth1
run_guest ARGS='nemu0 -b'
ip link show dev br-nemu >/dev/null
reject run peer -- true
ip link add eth2 type veth peer name peer2
make -s -C "$nemu" net-up eth2 NEMU_BRIDGE=br-other NEMU_TAP=tap2
reject detach
make -s -C "$nemu" net-down NEMU_BRIDGE=br-nemu
ip link show dev br-other >/dev/null
make -s -C "$nemu" net-down
ip link delete eth2
check_restored

run_guest ARGS='nemu0 -b'
check_restored
run_guest ARGS='tap1 -b' NEMU_BRIDGE=custom NEMU_TAP=tap1
check_restored
if run_guest ARGS='nemu0 -b fail' 2>"$work/error"; then exit 1; fi
grep -q 'Error 42' "$work/error" || { cat "$work/error" >&2; exit 1; }
check_restored
if run_guest ARGS='nemu0 -b interrupt' 2>"$work/error"; then exit 1; fi
grep -q 'Error 143' "$work/error" || { cat "$work/error" >&2; exit 1; }
check_restored
if run_guest ARGS='nemu0 -b ctrl-c' 2>"$work/error"; then exit 1; fi
grep -q 'Error 130' "$work/error" || { cat "$work/error" >&2; exit 1; }
check_restored
reject run eth1 -- "$work/missing"
NEMU_NET=slirp reject run eth1 -- true
check_restored

# Unplug a USB-like uplink, then reuse its name on an independent network.
uplink attach eth1
ip link delete eth1
ip link add eth1 type veth peer name peer
ip link set eth1 master foreign up
uplink detach eth1
ip -j link show | python3 -c '
import json, sys
links = {item["ifname"]: item for item in json.load(sys.stdin)}
assert set(links) == {"lo", "eth1", "peer", "foreign"}
assert links["eth1"]["master"] == "foreign" and "UP" in links["eth1"]["flags"]
'
ip link set eth1 nomaster down
uplink attach eth1
ip link delete eth1
uplink detach eth1
ip -j link show | python3 -c '
import json, sys
assert {item["ifname"] for item in json.load(sys.stdin)} == {"lo", "foreign"}
'
echo 'NEMU UPLINK PASS'
TEST
