#!/usr/bin/env bash
set -euo pipefail

# Build and boot each ISA sequentially. A private Navy image keeps the user's
# installed games and disk image intact; only normal compiler caches are shared.
repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$repo_root"

check_dir=$(mktemp -d "${TMPDIR:-/tmp}/nwm-nanos-check.XXXXXX")
export AM_HOME="$repo_root/abstract-machine"
export NEMU_HOME="$repo_root/nemu"
export NAVY_HOME="$check_dir/navy"
unset NEMU_DISK_SNAPSHOT NAVY_RUNTIME
export NEMU_DISABLE_JIT=1
export SDL_VIDEODRIVER=dummy
export SDL_AUDIODRIVER=dummy

mkdir -p "$NAVY_HOME/fsimg/share" "$check_dir/config"

for entry in Makefile scripts libs apps tests; do
    ln -s "$repo_root/navy-apps/$entry" "$NAVY_HOME/$entry"
done

ln -s "$repo_root/navy-apps/fsimg/share/fonts" "$NAVY_HOME/fsimg/share/fonts"

for entry in .config .config.old .config.defconfig; do
    if [[ -f "$NEMU_HOME/$entry" ]]; then
        cp -p "$NEMU_HOME/$entry" "$check_dir/config/$entry"
    fi
done

restore_config() {
    local result=$?
    trap - EXIT

    # Restore generated configuration and rebuild the originally selected NEMU.
    # Keep the test logs even on failure so the exact guest output is reviewable.
    if [[ -f "$check_dir/config/.config" ]]; then
        cp -p "$check_dir/config/.config" "$NEMU_HOME/.config"

        if ! make -s -C "$NEMU_HOME" syncconfig > "$check_dir/restore.log" 2>&1 ||
           ! make -s -C "$NEMU_HOME" -j"${JOBS:-4}" >> "$check_dir/restore.log" 2>&1; then
            printf 'Failed to rebuild the original NEMU configuration; see %s\n' "$check_dir/restore.log" >&2
            result=1
        fi
    fi

    for entry in .config .config.old .config.defconfig; do
        if [[ -f "$check_dir/config/$entry" ]]; then
            cp -p "$check_dir/config/$entry" "$NEMU_HOME/$entry"
        else
            rm -f "$NEMU_HOME/$entry"
        fi
    done

    printf 'Verification logs: %s\n' "$check_dir"
    exit "$result"
}

trap restore_config EXIT

if (( $# == 0 )); then
    set -- riscv32 riscv32e riscv64
fi

for guest_isa in "$@"; do
    emulator_isa=$guest_isa
    case "$guest_isa" in
        riscv32) defconfig=riscv32-am-headless-jit_defconfig ;;
        riscv32e) defconfig=riscv32e-nanos-headless_defconfig; emulator_isa=riscv32 ;;
        riscv64) defconfig=riscv64-am-headless_defconfig ;;
        x86) defconfig=x86-am_defconfig ;;
        mips32) defconfig=mips32-am-headless_defconfig ;;
        *) printf 'Unsupported guest ISA: %s\n' "$guest_isa" >&2; exit 2 ;;
    esac

    printf 'Building NEMU for %s\n' "$guest_isa"
    make -s -C "$NEMU_HOME" "$defconfig" > "$check_dir/$guest_isa-nemu-build.log" 2>&1
    make -s -C "$NEMU_HOME" -j"${JOBS:-4}" >> "$check_dir/$guest_isa-nemu-build.log" 2>&1

    for workload in audio-test nwm-ipc-test nwm-smoke nwm-launcher-test; do
        if [[ "$workload" == audio-test ]]; then
            apps=
            tests=audio-test
            marker='AUDIO_TEST: PASS'
        elif [[ "$workload" == nwm-ipc-test ]]; then
            apps=
            tests=nwm-ipc-test
            marker='NWM_IPC_TEST: PASS'
        elif [[ "$workload" == nwm-smoke ]]; then
            # Build the normal terminal client too, even though the bounded
            # canvas test controls the two windows used for pixel assertions.
            apps="nwm nterm"
            tests=nwm-client-test
            marker='NWM_SMOKE_TEST: PASS'
        else
            apps="nwm nterm"
            tests=nwm-launcher-test
            marker='NWM_LAUNCHER_TEST: PASS'
        fi

        build_log="$check_dir/$guest_isa-$workload-build.log"
        run_log="$check_dir/$guest_isa-$workload-run.log"
        printf 'Checking %s on %s\n' "$workload" "$guest_isa"
        make -s -C "$NAVY_HOME" ISA="$guest_isa" FS_MODE=fat32 APPS="$apps" TESTS="$tests" ramdisk > "$build_log" 2>&1
        make -s -C "$repo_root/nanos-lite" ARCH="$guest_isa-nemu" NANOS_INIT="$workload" FS_MODE=fat32 \
            -j"${JOBS:-4}" image >> "$build_log" 2>&1

        if ! timeout "${NWM_TEST_TIMEOUT:-180}s" "$NEMU_HOME/build/$emulator_isa-nemu-interpreter" -b \
            "$repo_root/nanos-lite/build/nanos-lite-$guest_isa-nemu.bin" > "$run_log" 2>&1; then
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

        # The launcher check opens a real terminal through each input method.
        # Both shells must receive and execute their selftest command.
        if [[ "$workload" == nwm-launcher-test ]] &&
           [[ $(grep -c '^NTERM_SELFTEST: PASS' "$run_log") != 2 ||
              $(grep -cF 'NWM_LAUNCHER_TEST: isolated client devices and focus passed' "$run_log") != 1 ||
              $(grep -cF 'NWM_LAUNCHER_TEST: surviving window and adopted clients passed' "$run_log") != 1 ]]; then
            tail -n 45 "$run_log" >&2
            exit 1
        fi

        printf 'PASS: %s / %s\n' "$guest_isa" "$workload"
    done
done
