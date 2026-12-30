#!/usr/bin/env bash
# Build actual userspace programs, then boot each one from its own FAT32 disk.
# The optional C++ check consumes a prepared, read-only RV64 threaded sysroot.
set -Eeuo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
with_cxx=0
after_2038=0
while (( $# )); do
    case $1 in
        --cxx) with_cxx=1 ;;
        --after-2038) after_2038=1 ;;
        *) break ;;
    esac
    shift
done

if (( $# == 0 )) || [[ $# == 1 && $1 == all ]]; then
    set -- riscv32 riscv32e riscv64
fi

for isa in "$@"; do
    case "$isa" in
        riscv32|riscv32e|riscv64) ;;
        *) printf 'Usage: %s [--cxx] [--after-2038] [all | riscv32 riscv32e riscv64]\n' "$0" >&2; exit 2 ;;
    esac
done

if (( with_cxx )); then
    if [[ " $* " != *" riscv64 "* ]]; then
        printf '%s\n' '--cxx requires riscv64 in the target list' >&2
        exit 2
    fi

    sysroot=${NAVY_CXX_SYSROOT:-"$PWD/navy-apps/runtime/cxx/build/pthread/sysroot/riscv64-unknown-elf"}
    # Reject single-thread builds before copying a sysroot or rebuilding
    # the C libraries for targets that precede RV64 in the test list.
    if [[ ! -f $sysroot/build-manifest.txt ]] || ! grep -Fxq 'runtime=cxx-pthread' "$sysroot/build-manifest.txt"; then
        printf 'Expected a threaded sysroot at %s. Run bash tools/build-navy-cxx-runtime.sh --pthread first.\n' "$sysroot" >&2
        exit 2
    fi
fi

for dep in nemu/tools/softfloat/repo/.git navy-apps/libs/libc/.git navy-apps/libs/compiler-rt/repo/LICENSE.TXT; do
    if [[ ! -e $dep ]]; then
        printf 'Missing local dependency %s\n' "$dep" >&2
        exit 2
    fi
done

work=$(mktemp -d "${TMPDIR:-/tmp}/nanos-threads.XXXXXXXX")
printf 'Private build and test logs under %s\n' "$work"
rsync -aR --exclude='build/' --exclude='*.o' --exclude='*.d' \
    --exclude='nemu/include/config/' --exclude='nemu/include/generated/' --exclude='nanos-lite/src/syscall.h' \
    nemu/{Makefile,Kconfig,configs,src,include,scripts,tools/{fixdep,kconfig,difftest.mk}} \
    abstract-machine/{Makefile,scripts,am,klib} scripts/guest-build-config.mk \
    nanos-lite/{Makefile,src,include,resources} \
    navy-apps/{Makefile,scripts,libs/{libos,libc,compiler-rt,libndl,libminiSDL},runtime/cxx} \
    navy-apps/tests/{single-test,thread-test,wait-test,group-test,miniSDL-thread-test,cpp-thread-test} \
    tools/{check-navy-cxx-elf.py,nanos-tests/report.py} "$work/"
# SoftFloat tracks files below its own upstream build/ directory.
rsync -aR --exclude='nemu/tools/softfloat/build/' nemu/tools/softfloat "$work/"

if (( after_2038 )); then
    # Only the private guest RTC advances. Host time, scheduler charging
    # and relative sleep deadlines keep using their normal clocks.
    mkdir -p "$work/nemu/src/test-rtc"
    cp tools/nanos-tests/future-rtc.c "$work/nemu/src/test-rtc/"
    printf '%s\n' 'SRCS-y += src/test-rtc/future-rtc.c' 'LDFLAGS += -Wl,--wrap=get_real_time_us' \
        > "$work/nemu/src/test-rtc/filelist.mk"
fi

if (( with_cxx )); then
    mkdir -p "$work/navy-apps/runtime/cxx/build/pthread/sysroot"
    cp -a "$sysroot" "$work/navy-apps/runtime/cxx/build/pthread/sysroot/riscv64-unknown-elf"
fi

cd -- "$work"
unset ISA ARCH GUEST_ISA ENGINE NEMU_DEFCONFIG CROSS_COMPILE COMPILE_COMMANDS NEMU_EXIT_AFTER_INSTR NEMU_X86_JIT
unset NAVY_RUNTIME NAVY_CXX_SYSROOT NANOS_INIT NANOS_NET_TEST NWM_APP MAKEFLAGS MFLAGS STRACE
export PATH="$PATH:/opt/riscv/bin" TMPDIR="$work/tmp" CCACHE_DISABLE=1
export AM_HOME="$work/abstract-machine" NEMU_HOME="$work/nemu" NAVY_HOME="$work/navy-apps"
export SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=dummy NEMU_NET=off NEMU_SLIRP=0 NEMU_SDCARD=
export NEMU_JIT_STATS=1 NEMU_ATOMIC_STATS=1 NEMU_SCHED_HZ=${NEMU_SCHED_HZ:-250}
mkdir -p "$TMPDIR" "$NAVY_HOME"/{build,fsimg/bin} nanos-lite/build
ulimit -c 0
jobs=${JOBS:-2}

check_thread_tls() {
    # The executable's PT_TLS describes the data image. Relocations in the
    # unlinked object establish which addressing model the compiler used.
    local relocation=R_RISCV_TPREL_
    readelf -rW "navy-apps/tests/thread-test/build/$isa/main.o" > "$isa-thread-test.relocs"
    if ! grep -qF "$relocation" "$isa-thread-test.relocs"; then
        printf 'Missing local-exec TLS relocation %s in thread-test for %s\n' "$relocation" "$isa" >&2
        return 1
    fi
}

build_programme() {
    local test=$1 profile=$isa init=$1
    if [[ $test == cpp-thread-test ]]; then
        profile=$isa-cxx
    elif [[ $test == group-test ]]; then
        init=games
    fi

    make -s -j"$jobs" -C "navy-apps/tests/$test" ISA="$isa" app
    local binary="navy-apps/tests/$test/build/$test-$profile"
    readelf -lW "$binary" > "$isa-$test.phdr"
    grep -qE '^ +TLS +' "$isa-$test.phdr"

    if [[ $test == thread-test ]]; then
        check_thread_tls
    elif [[ $test == cpp-thread-test ]]; then
        python3 tools/check-navy-cxx-elf.py --pthread "$binary"
    fi

    if [[ $test == group-test ]]; then
        for game in onscripter pal fceux doom bird; do
            cp "$binary" "navy-apps/fsimg/bin/$game"
        done
    else
        cp "$binary" "navy-apps/fsimg/bin/$test"
    fi

    make -s -j"$jobs" -C nanos-lite ARCH="$isa-nemu" FS_MODE=fat32 NANOS_NET=0 NANOS_INIT="$init" \
        NANOS_SCHED=fair NANOS_SCHED_STATS=1 image
}

for isa in "$@"; do
    emulator_isa=$isa
    case "$isa" in
        riscv32) preset=riscv32-am-headless-jit_defconfig ;;
        riscv32e) preset=riscv32e-nanos-headless_defconfig; emulator_isa=riscv32 ;;
        riscv64) preset=riscv64-am-headless-jit-stats_defconfig ;;
    esac

    engines=(interpreter)
    if [[ $isa != riscv32e ]]; then
        engines+=(jit)
    fi

    tests=(single-test thread-test wait-test miniSDL-thread-test group-test)
    if [[ $isa == riscv64 && $with_cxx == 1 ]]; then
        tests+=(cpp-thread-test)
    fi

    build_log="$isa-build.log"
    # Preserve the caller's stderr even inside a redirected build function.
    exec 3>&2
    trap 'tail -40 "$build_log" >&3' ERR
    make -s -C nemu "$preset" >"$build_log" 2>&1
    make -s -C nemu -j"$jobs" SC55_PREPARED=0 SCEMU_PREPARED=0 app >>"$build_log" 2>&1

    for test in "${tests[@]}"; do
        build_programme "$test" >>"$build_log" 2>&1
        export NEMU_DISK_SNAPSHOT="$NAVY_HOME/build/ramdisk.img"
        python3 navy-apps/scripts/mkfat32.py navy-apps/fsimg "$NEMU_DISK_SNAPSHOT" >>"$build_log"
        sha256sum "$NEMU_DISK_SNAPSHOT" > "$isa-$test.sha256"
        for engine in "${engines[@]}"; do
            export NEMU_DISABLE_JIT=1
            if [[ $engine == jit ]]; then
                export NEMU_DISABLE_JIT=0
            fi

            log="$isa-$test-$engine.log"
            if ! timeout "${NANOS_TEST_TIMEOUT:-60}s" "nemu/build/$emulator_isa-nemu-interpreter" -b \
                "nanos-lite/build/nanos-lite-$isa-nemu.bin" >"$log" 2>&1 ||
                ! sha256sum --quiet --check "$isa-$test.sha256" ||
                ! python3 tools/nanos-tests/report.py "$isa" "$engine" "$test" "$log" "$after_2038"; then
                tail -60 "$log" >&2
                exit 1
            fi
        done
    done
    trap - ERR
    exec 3>&-
done
