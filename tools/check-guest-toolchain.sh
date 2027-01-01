#!/usr/bin/env bash
set -euo pipefail

# Check a selected toolchain/runtime workload through a real Nanos-lite boot.
# These focused checks do not establish complete language/library conformance.
# Run in a private tree so the active NEMU configuration is never modified.
repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$repo_root"

workload=${GUEST_TOOLCHAIN_WORKLOAD:-toolchain-test}

case "$workload" in
    toolchain-test) markers=('TOOLCHAIN_TEST: PASS') ;;
    cpp-runtime-test) markers=('CPP_CXX23: PASS' 'CPP_TERMINATION: PASS' 'CPP_RUNTIME_TEST: PASS') ;;
    cpp-thread-test) markers=('CPP-THREAD-TEST PASS') ;;
    *) printf 'Unsupported workload: %s\n' "$workload" >&2; exit 2 ;;
esac

if (( $# == 0 )); then
    if [[ "$workload" == cpp-* ]]; then
        set -- riscv64
    else
        set -- riscv64 riscv32 riscv32e
    fi
fi

# Reject misspelled targets before copying any sources.
for guest_isa in "$@"; do
    case "$guest_isa" in
        riscv64|riscv32|riscv32e) ;;
        *) printf 'Unsupported guest ISA: %s\n' "$guest_isa" >&2; exit 2 ;;
    esac
done

source tools/test-workspace.sh
setup_test_workspace guest-toolchain-check
prepare_guest_workspace "navy-apps/tests/$workload" navy-apps/tests/libc-soft-math-test.c
export NEMU_DISABLE_JIT=1

for guest_isa in "$@"; do
    emulator_isa=$guest_isa
    case "$guest_isa" in
        riscv64) defconfig=riscv64-am-headless_defconfig ;;
        riscv32) defconfig=riscv32-am-headless-jit_defconfig ;;
        riscv32e) defconfig=riscv32e-am-headless_defconfig; emulator_isa=riscv32 ;;
    esac

    run_log="$test_dir/$guest_isa-toolchain-run.log"
    build_log="$test_dir/$guest_isa-nemu-build.log"
    trap 'tail -45 "$build_log" >&2' ERR
    printf 'Building NEMU for %s\n' "$guest_isa"
    make -s -C "$NEMU_HOME" "$defconfig" > "$build_log" 2>&1
    make -s -C "$NEMU_HOME" -j"${JOBS:-4}" SC55_PREPARED=0 SCEMU_PREPARED=0 app >> "$build_log" 2>&1

    build_log="$test_dir/$guest_isa-toolchain-build.log"
    printf 'Checking %s on %s\n' "$workload" "$guest_isa"
    make -s -C "$NAVY_HOME" ISA="$guest_isa" FS_MODE=fat32 APPS="" TESTS="$workload" ramdisk > "$build_log" 2>&1
    make -s -C "$test_dir/nanos-lite" ARCH="$guest_isa-nemu" NANOS_INIT="$workload" \
        NAVY_APPS="" NAVY_TESTS="$workload" FS_MODE=fat32 -j"${JOBS:-4}" image >> "$build_log" 2>&1

    if [[ "$workload" == cpp-* ]]; then
        python3 "$repo_root/tools/check-navy-cxx-elf.py" --isa "$guest_isa" \
            "$NAVY_HOME/tests/$workload/build/$workload-$guest_isa-cxx" >> "$build_log" 2>&1
    fi

    trap - ERR
    if ! timeout "${TOOLCHAIN_TEST_TIMEOUT:-180}s" "$NEMU_HOME/build/$emulator_isa-nemu-interpreter" -b \
        "$test_dir/nanos-lite/build/nanos-lite-$guest_isa-nemu.bin" > "$run_log" 2>&1; then
        tail -n 100 "$run_log" >&2
        exit 1
    fi

    # Require both the program's assertions and the kernel's successful exit.
    # A printed marker alone must not hide a later guest crash or bad trap.
    for marker in "${markers[@]}" 'HIT GOOD TRAP'; do
        if ! rg -qF "$marker" "$run_log"; then
            printf 'Missing %s on %s\n' "$marker" "$guest_isa" >&2
            tail -n 100 "$run_log" >&2
            exit 1
        fi
    done

    if [[ $guest_isa == riscv32 && $workload == toolchain-test ]]; then
        bash tools/check-libc-soft-math.sh "$NAVY_HOME/tests/$workload/build/$workload-riscv32"
    fi

    printf 'PASS: %s / %s\n' "$guest_isa" "$workload"
done
