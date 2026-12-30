#!/usr/bin/env bash
set -euo pipefail

source "$(dirname -- "${BASH_SOURCE[0]}")/net-test-common.sh"
setup_net_test --bare "$@"

guests=(net-loopback)
modes=(default off loopback)

if [[ $suite == --slirp ]]; then
    guests+=(net-slirp)
    modes+=(slirp)
fi

for guest in "${guests[@]}"; do
    mkdir "$work/$guest"
    ln -s "$root/am-kernels/tests/$guest"/{Makefile,main.c} "$work/$guest/"

    if ! make -s -C "$work/$guest" -j"${JOBS:-4}" ARCH="$isa-nemu" image >>"$work/build.log" 2>&1; then
        cat "$work/build.log" >&2
        exit 1
    fi
done

# Subshells keep the default case unset. Both engines use the same images.
check_boot() (
    local engine=$1 mode=$2 expected='NET ABSENT PASS' guest=net-loopback log="$work/run.log"
    select_net_engine "$engine"

    if [[ $mode != default ]]; then
        export NEMU_NET=$mode
    fi

    if [[ $mode == loopback ]]; then
        expected='NET LOOPBACK PASS'
    elif [[ $mode == slirp ]]; then
        guest=net-slirp
        expected='NET SLIRP ARP PASS'
    fi

    if ! timeout 30s "$nemu_binary" -b "$work/$guest/build/$guest-$isa-nemu.bin" >"$log" 2>&1 ||
        ! check_net_engine "$engine" "$log" || ! check_net_trap "$log" ||
        { [[ $mode == slirp ]] && ! grep -q '^ARP gateway ' "$log"; } ||
        [[ $(grep -Ec '^NET .* PASS$' "$log") != 1 ]] || ! grep -qxF "$expected" "$log"; then
        printf 'FAIL %s %s %s\n' "$isa" "$engine" "$mode" >&2
        cat "$log" >&2
        exit 1
    fi

    printf 'PASS %s %s %s\n' "$isa" "$engine" "$mode"

    if [[ $mode == slirp ]]; then
        grep '^ARP gateway ' "$log"

        if [[ $engine == jit ]]; then
            grep -oE 'JIT instructions = [0-9]+' "$log"
        fi
    fi
)

for engine in "${engines[@]}"; do
    for mode in "${modes[@]}"; do
        check_boot "$engine" "$mode"
    done
done
