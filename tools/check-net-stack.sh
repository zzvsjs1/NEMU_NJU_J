#!/usr/bin/env bash
set -euo pipefail

source "$(dirname -- "${BASH_SOURCE[0]}")/net-test-common.sh"
setup_net_test "$@" --slirp

start_net_test_server

unset NANOS_INIT
build_net_kernel NANOS_NET_TEST=1 NET_TEST_PORT="$port" NET_TEST_DNS_PORT="$dns_port"

for engine in "${engines[@]}"; do
    select_net_engine "$engine"

    for mode in off slirp; do
        expected='NET ABSENT PASS'

        if [[ $mode == slirp ]]; then
            expected='NET STACK PASS'
        fi

        log="$work/$engine-$mode.log"

        if ! NEMU_NET="$mode" NEMU_NET_HOST_LOOPBACK=1 timeout 60s "$nemu_binary" -b \
                "$kernel_image" >"$log" 2>&1 ||
            ! check_net_engine "$engine" "$log" || ! check_net_trap "$log" ||
            ! grep -qxF "$expected" "$log"; then
            printf 'FAIL %s %s %s\n' "$isa" "$engine" "$mode" >&2
            cat "$log" >&2
            exit 1
        fi

        printf 'PASS %s %s %s\n' "$isa" "$engine" "$mode"
        grep '^NET .* PASS$' "$log"

        if [[ $engine == jit ]]; then
            grep -oE 'JIT instructions = [0-9]+' "$log"
        fi
    done
done
