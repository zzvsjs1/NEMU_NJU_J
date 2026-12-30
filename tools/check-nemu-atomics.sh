#!/usr/bin/env bash
# Exercise the actual AM exchange, compiler-generated RMW sequences, guest
# fault handlers and preempted contexts on every supported execution engine.
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
if (( $# == 0 )) || [[ $# == 1 && $1 == all ]]; then
    set -- riscv32 riscv64 riscv32e riscv32e-nanos
fi

needs_softfloat=0
for isa in "$@"; do
    case $isa in
        riscv32|riscv64) needs_softfloat=1 ;;
        riscv32e|riscv32e-nanos) ;;
        *) printf 'Usage: %s [all | riscv32 riscv64 riscv32e riscv32e-nanos]\n' "$0" >&2; exit 2 ;;
    esac
done

if [[ $(uname -m) != x86_64 ]]; then
    printf 'The native atomic and JIT checks require an x86-64 host.\n' >&2
    exit 2
fi

if (( needs_softfloat )) && [[ ! -d nemu/tools/softfloat/repo/.git ]]; then
    printf 'Missing prepared local dependency nemu/tools/softfloat/repo.\n' >&2
    exit 2
fi

# Never select a preset or create a disk in the source checkout. Use
# KEEP_TEST_ARTIFACTS=1 to inspect raw output and both disassemblies.
repo=$PWD
source tools/test-workspace.sh
setup_test_workspace nemu-atomics
work=$test_dir
cd "$work"
unset ISA ARCH GUEST_ISA ENGINE NEMU_DEFCONFIG RV32E_A CROSS_COMPILE COMPILE_COMMANDS NEMU_EXIT_AFTER_INSTR NEMU_DISK_SNAPSHOT MAKEFLAGS MFLAGS
export PATH="$PATH:/opt/riscv/bin" TMPDIR="$work/tmp" CCACHE_DISABLE=1
export NAVY_HOME="$work/navy-apps"
export AM_RUNTIME_DIR="$repo/navy-apps/scripts/runtime"
export SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=dummy NEMU_NET=off NEMU_SLIRP=0 NEMU_SDCARD=
export NEMU_JIT_STATS=1 NEMU_ATOMIC_STATS=1
mkdir -p "$TMPDIR" "$NAVY_HOME/build"
printf '\x44\x33\x22\x11' > "$NAVY_HOME/build/ramdisk.img"
truncate -s 512 "$NAVY_HOME/build/ramdisk.img"
ulimit -c 0

jobs=${JOBS:-2}

# The build group captures stderr. Preserve the original stream for failures
# so tail never appends a copy of a failed build to its own log.
exec 3>&2
for isa in "$@"; do
    target=$isa
    arch=$isa-nemu
    am_options=()
    case $isa in
        riscv32) preset=riscv32-am-headless-jit_defconfig ;;
        riscv64) preset=riscv64-am-headless-jit-stats_defconfig ;;
        riscv32e|riscv32e-nanos)
            target=riscv32
            arch=riscv32e-nemu
            if [[ $isa == riscv32e-nanos ]]; then
                am_options=(RV32E_A=1)
            fi
            ;;
    esac

    # RV32 and both RV32E presets share a NEMU binary name, and both E
    # guests share AM archive names. Keep objects and configurations separate.
    build="$work/$isa"
    cd "$repo"
    rsync -aR --exclude='build/' --exclude='*.o' --exclude='*.d' \
        --exclude='nemu/include/config/' --exclude='nemu/include/generated/' \
        nemu/{Makefile,Kconfig,src,scripts,configs,include,tools/{fixdep,kconfig,difftest.mk}} \
        abstract-machine/{Makefile,scripts,am,klib} scripts/guest-build-config.mk am-kernels/tests/atomics "$build/"
    if [[ $isa == riscv32 || $isa == riscv64 ]]; then
        # The upstream SoftFloat repository tracks files in its build directory.
        rsync -aR --exclude='nemu/tools/softfloat/build/' nemu/tools/softfloat "$build/"
    fi

    cd "$work"
    export AM_HOME="$build/abstract-machine" NEMU_HOME="$build/nemu"
    suite="$build/am-kernels/tests/atomics"
    build_log="$isa-build.log"
    image="$suite/build/nemu-atomics-$arch"
    binary="$target-nemu-interpreter"
    trap 'tail -40 "$build_log" >&3' ERR
    {
        make -s -j"$jobs" -C "$suite" ARCH="$arch" "${am_options[@]}" image
        if [[ $arch == riscv32e-nemu ]]; then
            # Keep the AM stamp but change the emulator underneath it. A
            # second invocation must restore the requested A extension.
            make -s -C "$suite" ARCH="$arch" "${am_options[@]}" nemu-config
            if [[ $isa == riscv32e ]]; then
                make -s -C "$NEMU_HOME" riscv32e-nanos-headless_defconfig
            else
                make -s -C "$NEMU_HOME" riscv32e-am-headless_defconfig
            fi
            make -s -C "$suite" ARCH="$arch" "${am_options[@]}" nemu-config
        else
            make -s -C "$NEMU_HOME" "$preset"
        fi
        make -s -j"$jobs" -C "$NEMU_HOME" SC55_PREPARED=0 SCEMU_PREPARED=0 app
        if [[ $isa != riscv32e ]]; then
            make -s -C "$NEMU_HOME" -f Makefile -f "$suite/host.mk" SC55_PREPARED=0 SCEMU_PREPARED=0 atomic-host
        fi
    } > "$build_log" 2>&1
    trap - ERR

    cp "$image.txt" "$isa-guest.txt"
    readelf -A "$image.elf" > "$isa-attributes.txt"
    objdump -d "$NEMU_HOME/build/obj-$binary/src/memory/atomic.o" > "$isa-host.txt"
    cp "$NEMU_HOME/.config" "$isa.config"
    engines=(interpreter)
    if [[ $arch != riscv32e-nemu ]]; then
        engines+=(jit)
    fi

    for engine in "${engines[@]}"; do
        export NEMU_DISABLE_JIT=1
        if [[ $engine == jit ]]; then
            export NEMU_DISABLE_JIT=0
        fi

        log="$isa-$engine.log"
        if ! timeout 30s "$NEMU_HOME/build/$binary" -b "$image.bin" > "$log" 2>&1; then
            grep -E 'ATOMIC |AM Panic|BAD TRAP|ABORT|Assertion' "$log" >&2 || tail -50 "$log" >&2
            exit 1
        fi

        python3 "$suite/report.py" "$isa" "$engine"
    done

    if [[ $isa != riscv32e ]]; then
        if ! NEMU_DISABLE_JIT=0 timeout 30s "$NEMU_HOME/build/atomic-host" > "$isa-state.log" 2>&1 || ! grep -q 'ATOMIC HOST STATE OK' "$isa-state.log"; then
            tail -30 "$isa-state.log" >&2
            exit 1
        fi
    fi
done
