#!/usr/bin/env bash
# Run a real Linux Ethernet segment without touching the host's links or routes.
set -euo pipefail

if (( $# > 1 )) || [[ $# == 1 && ! $1 =~ ^(all|riscv32|riscv32e|riscv64)$ ]]; then
    printf 'Usage: %s [all|riscv64|riscv32|riscv32e]\n' "$0" >&2
    exit 2
fi

if [[ ${1:-all} == all ]]; then
    for target in riscv64 riscv32 riscv32e; do
        bash "$0" "$target"
    done
    exit 0
fi

for command in unshare ip ping python3; do
    command -v "$command" >/dev/null || { echo "Missing TAP test dependency: $command" >&2; exit 1; }
done

source "$(dirname -- "${BASH_SOURCE[0]}")/net-test-common.sh"
setup_net_test "$1" --tap
build_net_client 192.0.2.1
export NEMU_DISK_SNAPSHOT="$work/ready/build/ramdisk.img"
export NEMU_NET=tap NEMU_TAP=tap0 NEMU_NET_MAC=02:4e:45:4d:55:01

for engine in "${engines[@]}"; do
    select_net_engine "$engine"
    log="$work/$engine.log"
    serial="$log.serial"
    report="$log.peer"
    # A fresh namespace per boot also removes neighbour entries, DHCP state
    # and outstanding TCP connections. The veth crosses the bridge like an
    # external machine, with no address on either the bridge or the TAP.
    if ! unshare --user --map-root-user --net bash -s -- "$root" "$report" "$nemu_binary" "$kernel_image" "$log" "$serial" <<'LAN'
set -euo pipefail
root=$1
report=$2
unset SUDO_UID
ip link set lo up
ip link add br0 type bridge
ip link set br0 up
ip link add uplink type veth peer name peer0
ip link set uplink master br0 up
bash "$root/tools/nemu-tap.sh" up br0 "$NEMU_TAP"

# Give the peer its own IP stack. In one namespace Linux can answer ARP
# for the peer's address on br0 as well, bypassing the simulated uplink.
coproc PEER {
    exec unshare --net bash -eu -c '
        echo ready
        read -r -t 5 interface
        ip address add 192.0.2.1/24 dev "$interface"
        ip link set "$interface" up
        exec timeout 70s python3 "$1/tools/net-tap-peer.py" --interface "$interface" --mac "$NEMU_NET_MAC" --report "$2"
    ' peer "$root" "$report"
}
peer_pid=$PEER_PID
trap 'kill "$peer_pid" 2>/dev/null || true; wait "$peer_pid" 2>/dev/null || true' EXIT
read -r -t 5 state <&"${PEER[0]}"
[[ $state == ready ]]
ip link set peer0 netns "$peer_pid"
echo peer0 >&"${PEER[1]}"
read -r -t 5 port <&"${PEER[0]}"
[[ $port == 18080 ]]
timeout 60s "$3" -b "$4" >"$5" 2>"$6"
wait "$peer_pid"
trap - EXIT
bash "$root/tools/nemu-tap.sh" down br0 "$NEMU_TAP"
LAN
    then
        printf 'FAIL %s %s TAP boot\n' "$isa" "$engine" >&2
        tail -n 30 "$serial" "$report" "$log" >&2 || true
        exit 1
    fi

    if ! check_net_engine "$engine" "$log" || ! check_net_trap "$log" ||
        ! grep -Fxq "NEMU TAP $NEMU_TAP MAC $NEMU_NET_MAC" "$serial" ||
        ! grep -Fxq 'Network IPv4 192.0.2.15' "$serial" ||
        ! grep -Fq 'Load exec filename = /bin/net-api' "$serial" ||
        ! grep -Fxq 'NAVY UDP PASS' "$serial" || ! grep -Fxq 'NAVY TCP PASS' "$serial" ||
        ! grep -Fxq 'NAVY SERVER PASS' "$serial" ||
        ! diff -u <(printf '%s\n' "DHCP 192.0.2.15 $NEMU_NET_MAC" "ARP 192.0.2.15 $NEMU_NET_MAC" 'ICMP 192.0.2.15' \
                'UDP 6e6176790075647000' 'TCP 6144' 'TCP 6144' 'TCP 6144' 'SERVER 18080 W A B') "$report"; then
        printf 'FAIL %s %s TAP verification\n' "$isa" "$engine" >&2
        cat "$serial" "$report" >&2
        exit 1
    fi

    printf 'PASS %s %s tap (DHCP, ARP, inbound ICMP, UDP, TCP, bind, listen, accept)\n' "$isa" "$engine"
    cat "$report"
    if [[ $engine == jit ]]; then
        grep -oE 'JIT instructions = [0-9]+' "$log"
    fi
done
