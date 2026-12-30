#!/usr/bin/env bash
# Boot the regular Nanos-lite kernel and run the Navy C/C++ client from FAT32.
set -euo pipefail

if (( $# > 1 )) || [[ $# == 1 && ! $1 =~ ^(all|riscv32|riscv32e|riscv64)$ ]]; then
    printf 'Usage: %s [all|riscv32|riscv32e|riscv64]\n' "$0" >&2
    exit 2
fi

if [[ ${1:-} == all ]]; then
    for target in riscv64 riscv32 riscv32e; do
        bash "$0" "$target"
    done

    exit 0
fi

source "$(dirname -- "${BASH_SOURCE[0]}")/net-test-common.sh"
setup_net_test "$@" --slirp
start_net_test_server --report "$work/peer.log"
build_net_client "$port" "$dns_port"

check_client_boot() (
    local engine=$1 mode=$2 status=0
    local log="$work/$engine-$mode.log" serial="$work/$engine-$mode.serial"
    local expected_status expected_trap messages report description i
    select_net_engine "$engine"

    if [[ $mode == off ]]; then
        # The ordinary application treats ENETDOWN (Navy errno 115) as a
        # failure. Verify propagation through libc, SYS_exit and NEMU.
        expected_status=1
        expected_trap='HIT BAD TRAP'
        messages='UDP echo failed (errno 115)'
        report=''
        description='ENETDOWN'
    else
        export NEMU_NET_HOST_LOOPBACK=1
        expected_status=0
        expected_trap='HIT GOOD TRAP'
        messages=$'NAVY UDP PASS\nNAVY TCP PASS\nNAVY SOCKET CANCEL PASS'
        messages+=$'\nNAVY THREAD DNS PASS\nNAVY THREAD TCP PASS\nNAVY THREAD UDP TIMEOUT PASS'

        # The UDP payload is the C array "navy\0udp", including its terminator.
        report=$'UDP 6e6176790075647000\nTCP 6144\nTCP 6144\nTCP 6144'
        report+=$'\nDNS CANCEL NXDOMAIN OK\nTCP PAIR 6144 6144'

        # The peer records the exact bytes of "shared", ten "cancel" probes,
        # "reuse" and "timeout" so stale or duplicated datagrams fail the run.
        report+=$'\nUDP 736861726564'
        for ((i = 0; i < 10; ++i)); do
            report+=$'\nUDP 63616e63656c'
        done

        report+=$'\nUDP 7265757365\nUDP 74696d656f7574'
        description='UDP, TCP, EOF, pthread cancellation, concurrent DNS/TCP, fd reuse, independent timeouts'
    fi

    # Each child gets private dirty pages on the same read-only image.
    export NEMU_DISK_SNAPSHOT="$work/ready/build/ramdisk.img"
    : > "$work/peer.log"

    # Keep the serial transcript in order, independent of buffered emulator output.
    NEMU_NET="$mode" timeout 60s "$nemu_binary" -b "$kernel_image" >"$log" 2>"$serial" || status=$?

    if [[ $status != "$expected_status" ]] || ! check_net_engine "$engine" "$log" ||
        ! check_net_trap "$log" "$expected_trap" || ! grep -qF "disk: using NEMU_DISK_SNAPSHOT" "$log" ||
        [[ $(grep -Ec 'Load exec filename = /bin/net-api([[:cntrl:]]|$)' "$serial") != 1 ]] ||
        ! diff -u <(printf 'Network peer 10.0.2.2 port %s\n%s\n' "$port" "$messages") \
            <(grep -E '^(Network peer |NAVY |UDP echo failed |TCP exchange )' "$serial") ||
        [[ $(<"$work/peer.log") != "$report" ]]; then
        printf 'FAIL %s %s %s Navy client (exit %d, expected %d)\n' "$isa" "$engine" "$mode" "$status" "$expected_status" >&2
        cat "$serial" "$work/peer.log" "$log" >&2
        exit 1
    fi

    printf 'PASS %s %s %s /bin/net-api (%s)\n' "$isa" "$engine" "$mode" "$description"

    if [[ $engine == jit && $mode == slirp ]]; then
        grep -oE 'JIT instructions = [0-9]+' "$log"
    fi
)

mkdir -p "$NAVY_HOME/build"

for engine in "${engines[@]}"; do
    check_client_boot "$engine" off
    check_client_boot "$engine" slirp
done
