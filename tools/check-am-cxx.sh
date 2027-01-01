#!/usr/bin/env bash
set -euo pipefail

# Exercise the freestanding AM runtime without a Nanos-lite or Navy userspace.
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
if (( $# == 0 )); then
    set -- riscv32 riscv32e riscv64
fi

source tools/test-workspace.sh
setup_test_workspace am-cxx
prepare_guest_workspace abstract-machine/tools/insert-arg.py
export NEMU_DISABLE_JIT=1
guest="$AM_HOME/klib/tests/cxx23"

for isa in "$@"; do
    case "$isa" in
        riscv32) preset=riscv32-am-headless-jit_defconfig; base=rv32i ;;
        riscv32e) preset=riscv32e-am-headless_defconfig; base=rv32e ;;
        riscv64) preset=riscv64-am-headless_defconfig; base=rv64i ;;
        *) printf 'Unsupported guest ISA: %s\n' "$isa" >&2; exit 2 ;;
    esac

    log="$test_dir/$isa-build.log"
    trap 'tail -80 "$log" >&2' ERR
    printf 'Building NEMU for %s\n' "$isa"
    make -s -C "$NEMU_HOME" "$preset" > "$log" 2>&1
    make -s -C "$NEMU_HOME" -j"${JOBS:-4}" SC55_PREPARED=0 SCEMU_PREPARED=0 app >> "$log" 2>&1
    make -s -C "$guest" ARCH="$isa-nemu" check-headers >> "$log" 2>&1

    for mode in return exit quick immediate exit-throw quick-throw destructor-throw halt recursive oom uncaught; do
        log="$test_dir/$isa-$mode.log"
        make -s -C "$guest" -j"${JOBS:-4}" ARCH="$isa-nemu" insert-arg mainargs="$mode" > "$log" 2>&1
        if [[ $mode == return ]]; then
            elf="$guest/build/am-cxx-test-$isa-nemu.elf"
            metadata="$test_dir/$isa.elf.txt"
            "${CROSS_COMPILE:-riscv64-unknown-elf-}readelf" -WAhsS "$elf" > "$metadata"
            grep -Eq "Tag_RISCV_arch: \"$base[0-9].*_a[0-9]" "$metadata"
            for symbol in .eh_frame .gcc_except_table __register_frame_info __dynamic_cast _Unwind_RaiseException; do
                grep -qF "$symbol" "$metadata"
            done
            if grep -E ' TLS | (pthread_|__atomic_[[:alnum:]_]+_(8|16)$)' "$metadata" >&2; then
                printf 'Unexpected hosted or wide atomic dependency in %s\n' "$elf" >&2
                exit 1
            fi
        fi
        status=0
        timeout -k 2s 30s "$NEMU_HOME/build/${isa%e}-nemu-interpreter" -b \
            "$guest/build/am-cxx-test-$isa-nemu.bin" >> "$log" 2>&1 || status=$?

        # The normal exit marker is printed only by the last fini_array callback.
        case "$mode" in
            return|exit) marker='AM C++23 PASS' ;;
            quick) marker='AM quick exit PASS' ;;
            immediate) marker='AM immediate exit' ;;
            exit-throw|quick-throw|destructor-throw) marker='AM exit terminate PASS' ;;
            halt) marker='AM immediate halt' ;;
            recursive) marker='AM Panic: recursive local static initialisation' ;;
            oom) marker='AM bad_alloc PASS' ;;
            uncaught) marker='AM Panic: abort' ;;
        esac
        grep -qF "$marker" "$log"
        if [[ $mode == recursive || $mode == uncaught ]]; then
            [[ $status == 1 ]]
            grep -qF 'HIT BAD TRAP' "$log"
        else
            [[ $status == 0 ]]
            grep -qF 'HIT GOOD TRAP' "$log"
            if [[ $mode == return || $mode == exit || $mode == oom ]]; then
                grep -qF 'AM C++23 features PASS' "$log"
                grep -qF 'AM RTTI PASS' "$log"
                grep -qF 'AM exceptions PASS' "$log"
                grep -qF 'AM C++23 PASS' "$log"
            elif grep -qF 'AM C++23 PASS' "$log"; then
                printf 'Unexpected normal finalisation during %s\n' "$mode" >&2
                exit 1
            fi
        fi

        printf 'PASS: %s / %s\n' "$isa" "$mode"
    done
    trap - ERR
done
