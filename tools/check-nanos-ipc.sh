#!/usr/bin/env bash
set -euo pipefail

# Build and boot each ISA sequentially. A private Navy image keeps the user's
# installed games and disk image intact; only normal compiler caches are shared.
repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$repo_root"

source tools/test-workspace.sh
setup_test_workspace nanos-ipc-check
prepare_guest_workspace navy-apps/libs/libndl navy-apps/tests/{nwm-ipc-test,audio-test}
export NEMU_DISABLE_JIT=1

if (( $# == 0 )); then
    set -- riscv32 riscv32e riscv64
fi

for guest_isa in "$@"; do
    emulator_isa=$guest_isa
    case "$guest_isa" in
        riscv32) defconfig=riscv32-am-headless-jit_defconfig ;;
        riscv32e) defconfig=riscv32e-nanos-headless_defconfig; emulator_isa=riscv32 ;;
        riscv64) defconfig=riscv64-am-headless_defconfig ;;
        *) printf 'Unsupported guest ISA: %s\n' "$guest_isa" >&2; exit 2 ;;
    esac

    build_log="$test_dir/$guest_isa-nemu-build.log"
    trap 'tail -45 "$build_log" >&2' ERR
    printf 'Building NEMU for %s\n' "$guest_isa"
    make -s -C "$NEMU_HOME" "$defconfig" > "$build_log" 2>&1
    make -s -C "$NEMU_HOME" -j"${JOBS:-4}" SC55_PREPARED=0 SCEMU_PREPARED=0 app >> "$build_log" 2>&1

    trap - ERR
    for workload in audio-test nwm-ipc-test; do
        case "$workload" in
            audio-test) marker='AUDIO_TEST: PASS' ;;
            nwm-ipc-test) marker='NWM_IPC_TEST: PASS' ;;
        esac

        build_log="$test_dir/$guest_isa-$workload-build.log"
        run_log="$test_dir/$guest_isa-$workload-run.log"
        printf 'Checking %s on %s\n' "$workload" "$guest_isa"
        trap 'tail -45 "$build_log" >&2' ERR
        make -s -C "$NAVY_HOME" ISA="$guest_isa" FS_MODE=fat32 APPS="" TESTS="$workload" ramdisk > "$build_log" 2>&1
        make -s -C "$test_dir/nanos-lite" ARCH="$guest_isa-nemu" NANOS_INIT="$workload" FS_MODE=fat32 \
            -j"${JOBS:-4}" image >> "$build_log" 2>&1

        trap - ERR
        if ! timeout "${NANOS_IPC_TIMEOUT:-180}s" "$NEMU_HOME/build/$emulator_isa-nemu-interpreter" -b \
            "$test_dir/nanos-lite/build/nanos-lite-$guest_isa-nemu.bin" > "$run_log" 2>&1; then
            tail -n 45 "$run_log" >&2
            exit 1
        fi

        if [[ $(grep -cF "$marker" "$run_log") != 1 ]] ||
           [[ $(grep -Eo 'HIT (GOOD|BAD) TRAP' "$run_log") != 'HIT GOOD TRAP' ]] ||
           ! grep -qx 'CONFIG_ENGINE_INTERPRETER=y' "$NEMU_HOME/.config"; then
            tail -n 45 "$run_log" >&2
            exit 1
        fi

        if grep -Eq '^CONFIG_(RV32|RV64|X86)_JIT=y$' "$NEMU_HOME/.config" &&
           ! grep -qF 'jit: disabled by NEMU_DISABLE_JIT=1' "$run_log"; then
            echo "Interpreter selection was not confirmed for $guest_isa" >&2
            exit 1
        fi

        printf 'PASS: %s / %s\n' "$guest_isa" "$workload"
    done
done
