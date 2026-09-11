#!/usr/bin/env bash
set -euo pipefail

# Check the guest dialects, basic C++ object lifetime and runtime, and the C/C++
# ABI through a real Nanos-lite boot. This does not check libstdc++ support.
# Build each ISA sequentially; only compiler caches are shared with normal builds.
repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$repo_root"

if (( $# == 0 )); then
    set -- riscv64 riscv32
fi

# Reject misspelled targets before changing any saved NEMU configuration.
for guest_isa in "$@"; do
    case "$guest_isa" in
        riscv64|riscv32|x86|mips32) ;;
        *) printf 'Unsupported guest ISA: %s\n' "$guest_isa" >&2; exit 2 ;;
    esac
done

check_dir=$(mktemp -d "${TMPDIR:-/tmp}/guest-toolchain-check.XXXXXX")
export AM_HOME="$repo_root/abstract-machine"
export NEMU_HOME="$repo_root/nemu"
export NAVY_HOME="$check_dir/navy"
export NEMU_DISABLE_JIT=1
export SDL_VIDEODRIVER=dummy
export SDL_AUDIODRIVER=dummy

# Keep both installed applications and the writable disk image private. NEMU
# opens this image through NAVY_HOME, so the user's installed games stay intact.
mkdir -p "$NAVY_HOME/fsimg/share" "$check_dir/config"

for entry in Makefile scripts libs apps tests; do
    ln -s "$repo_root/navy-apps/$entry" "$NAVY_HOME/$entry"
done

for entry in .config .config.old .config.defconfig; do
    if [[ -f "$NEMU_HOME/$entry" ]]; then
        cp -p "$NEMU_HOME/$entry" "$check_dir/config/$entry"
    fi
done

restore_config() {
    local result=$?
    local entry
    trap - EXIT

    # Restore generated headers and the original NEMU binary as well as the
    # saved files. Keep all logs, including a failed restoration, for review.
    if [[ -f "$check_dir/config/.config" ]]; then
        cp -p "$check_dir/config/.config" "$NEMU_HOME/.config"

        if ! make -s -C "$NEMU_HOME" syncconfig > "$check_dir/restore.log" 2>&1 ||
           ! make -s -C "$NEMU_HOME" -j"${JOBS:-4}" >> "$check_dir/restore.log" 2>&1; then
            printf 'Failed to rebuild the original NEMU configuration; see %s\n' "$check_dir/restore.log" >&2
            result=1
        fi
    fi

    # syncconfig can rewrite backup files, so restore their exact saved state
    # after rebuilding. Files absent before the check must remain absent.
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

for guest_isa in "$@"; do
    case "$guest_isa" in
        riscv64) defconfig=riscv64-am-headless_defconfig ;;
        riscv32) defconfig=riscv32-am-headless-jit_defconfig ;;
        x86) defconfig=x86-am_defconfig ;;
        mips32) defconfig=mips32-am-headless_defconfig ;;
    esac

    build_log="$check_dir/$guest_isa-toolchain-build.log"
    run_log="$check_dir/$guest_isa-toolchain-run.log"
    printf 'Building NEMU for %s\n' "$guest_isa"
    make -s -C "$NEMU_HOME" "$defconfig" > "$check_dir/$guest_isa-nemu-build.log" 2>&1
    make -s -C "$NEMU_HOME" -j"${JOBS:-4}" >> "$check_dir/$guest_isa-nemu-build.log" 2>&1

    printf 'Checking toolchain-test on %s\n' "$guest_isa"
    make -s -C "$NAVY_HOME" ISA="$guest_isa" FS_MODE=fat32 APPS="" TESTS=toolchain-test ramdisk > "$build_log" 2>&1
    make -s -C "$repo_root/nanos-lite" ARCH="$guest_isa-nemu" NANOS_INIT=toolchain-test \
        NAVY_APPS="" NAVY_TESTS=toolchain-test FS_MODE=fat32 -j"${JOBS:-4}" image >> "$build_log" 2>&1

    if ! timeout "${TOOLCHAIN_TEST_TIMEOUT:-180}s" "$NEMU_HOME/build/$guest_isa-nemu-interpreter" -b \
        "$repo_root/nanos-lite/build/nanos-lite-$guest_isa-nemu.bin" > "$run_log" 2>&1; then
        tail -n 45 "$run_log" >&2
        exit 1
    fi

    # Require both the program's assertions and the kernel's successful exit.
    # A printed marker alone must not hide a later guest crash or bad trap.
    if ! rg -qF 'TOOLCHAIN_TEST: PASS' "$run_log" || ! rg -qF 'HIT GOOD TRAP' "$run_log"; then
        tail -n 45 "$run_log" >&2
        exit 1
    fi

    printf 'PASS: %s / toolchain-test\n' "$guest_isa"
done
