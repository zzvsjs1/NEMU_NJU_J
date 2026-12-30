#!/usr/bin/env bash
# Source from a test driver with errexit enabled. Only the directory created by
# this invocation is disposable, even if the driver changes cwd or TMPDIR.
setup_test_workspace() {
    local parent
    parent=$(cd -- "${TMPDIR:-/tmp}" && pwd -P)
    test_dir=$(mktemp -d -- "$parent/$1.XXXXXXXX")
    readonly test_dir
    trap 'finish_test_workspace "$?"' EXIT
    trap 'exit 129' HUP
    trap 'exit 130' INT
    trap 'exit 143' TERM
}

finish_test_workspace() {
    local status=$1
    trap - EXIT ERR
    trap '' HUP INT TERM

    if [[ ${KEEP_TEST_ARTIFACTS:-0} == 1 ]]; then
        printf 'Kept test files in %s\n' "$test_dir" >&2
    else
        if (( status != 0 )); then
            printf 'Re-run with KEEP_TEST_ARTIFACTS=1 to retain the test files.\n' >&2
        fi

        rm -rf -- "$test_dir"
    fi

    exit "$status"
}

# Run from the checkout root. Restrict the copy to the selected programmes
# and their sources. In particular, no generated .d file in the working tree
# may retain an include path into the disposable directory.
prepare_guest_workspace() {
    export AM_HOME="$test_dir/abstract-machine" NEMU_HOME="$test_dir/nemu" NAVY_HOME="$test_dir/navy-apps"
    export AM_RUNTIME_DIR="$PWD/navy-apps/scripts/runtime"
    export NAVY_CXX_BUILD_DIR=${NAVY_CXX_BUILD_DIR:-"$PWD/navy-apps/runtime/cxx/build"}
    export SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=dummy NEMU_NET=off NEMU_SLIRP=0 NEMU_SDCARD=
    unset NEMU_DISK_SNAPSHOT NAVY_RUNTIME
    mkdir -p "$NAVY_HOME/fsimg/share" "$test_dir/nanos-lite/build"

    rsync -aR --exclude='build/' --exclude='*.o' --exclude='*.d' --exclude='ramdisk.img' \
        --exclude='nemu/include/config/' --exclude='nemu/include/generated/' --exclude='nanos-lite/src/syscall.h' \
        nemu/{Makefile,Kconfig,configs,src,include,scripts,tools/{fixdep,kconfig,difftest.mk}} \
        abstract-machine/{Makefile,scripts,am,klib} scripts/guest-build-config.mk \
        nanos-lite/{Makefile,src,include,resources} \
        navy-apps/{Makefile,libs/libos,runtime/cxx} "$@" "$test_dir/"
    # SoftFloat tracks sources under its own build/ directory.
    rsync -aR --exclude='nemu/tools/softfloat/build/' nemu/tools/softfloat "$test_dir/"

    # Share only runtime inputs and the locked, per-ABI installation cache.
    ln -s "$PWD/navy-apps/scripts" "$NAVY_HOME/scripts"
    ln -s "$PWD/navy-apps/libs/libc" "$NAVY_HOME/libs/libc"
    ln -s "$PWD/navy-apps/runtime/build" "$NAVY_HOME/runtime/build"
}
