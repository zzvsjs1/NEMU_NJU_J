#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
source_root=${RISCV_TOOLCHAIN_SOURCE:-"$repo_root/../riscv-gnu-toolchain"}
gcc_source="$source_root/gcc"
newlib_source="$source_root/newlib"
gcc_objects=${RISCV_GCC_BUILD:-"$source_root/build-gcc-newlib-stage2/gcc"}
profile="$repo_root/navy-apps/runtime/cxx"
build_root=${NAVY_CXX_BUILD_DIR:-"$profile/build"}/pthread

# Older invocations selected this same directory with --pthread.
if [[ ${1:-} == --pthread ]]; then
    shift
fi

if (( $# )); then
    printf 'usage: %s [--pthread]\n' "$0" >&2
    exit 2
fi

prefix="$build_root/sysroot"
target=riscv64-unknown-elf
sysroot="$prefix/$target"
jobs=${JOBS:-8}
gcc_revision=6afcc4f6da931eb93f3ab001a0dd9650ea71d1ea
newlib_revision=8ba4275b83ec27529f67e0d477611fa6d8d6e6bd
cc=$(command -v "${CROSS_COMPILE:-riscv64-unknown-elf-}gcc")
cxx=$(command -v "${CROSS_COMPILE:-riscv64-unknown-elf-}g++")
version=$($cc -dumpfullversion)
build_host=$($gcc_source/config.guess)
thread_config="$repo_root/navy-apps/libs/libos/include/navy/pthread_config.h"
profile_headers=("$profile/include/sys/dirent.h" "$thread_config" "$repo_root/navy-apps/libs/libos/src/nanos_thread_limits.h")
arch_flags=(-march=rv64ima_zicsr_zifencei -mabi=lp64 -mcmodel=medany -mno-relax -mstrict-align
            -D__NAVY_CXX_RUNTIME__ -ftls-model=local-exec -include "$thread_config")
common_flags='-O2 -g -ffunction-sections -fdata-sections -fexceptions -funwind-tables'
newlib_flags="$common_flags -D_POSIX_MODE -DREENTRANT_SYSCALLS_PROVIDED"
gcc_options=(--enable-threads=posix --enable-tls)

# The installed bare-metal driver reports its original single-thread multilib.
# Select POSIX for both target libraries and verify the generated headers below.
export gcc_cv_target_thread_file=posix

fail() {
    printf 'C++ runtime: %s\n' "$*" >&2
    exit 1
}

[[ "$version" == 16.1.0 ]] || fail "expected GCC 16.1.0, found $version"
[[ $($cc -dumpmachine) == "$target" ]] || fail "expected a $target compiler"
[[ -f "$gcc_objects/libgcc.mvars" ]] || fail 'set RISCV_GCC_BUILD to the matching configured GCC build directory'
[[ $(git -C "$gcc_source" rev-parse HEAD) == "$gcc_revision" ]] || fail 'GCC source revision does not match the pinned runtime'
[[ $(git -C "$newlib_source" rev-parse HEAD) == "$newlib_revision" ]] || fail 'Newlib source revision does not match the pinned runtime'
git -C "$gcc_source" diff --quiet HEAD -- || fail 'GCC sources contain tracked changes'
git -C "$newlib_source" diff --quiet HEAD -- || fail 'Newlib sources contain tracked changes'

mkdir -p "$build_root"
trap 'result=$?; if (( result != 0 )); then printf "Runtime build failed; logs: %s/logs\n" "$build_root" >&2; fi' EXIT
exec 9>"$build_root/.build.lock"
flock 9

# The sysroot is a single coherent build product. A changed recipe, compiler or
# platform header must not silently reuse libraries built with different flags.
{
    printf '%s\n' "$gcc_revision" "$newlib_revision" "$common_flags" "${arch_flags[*]}" "$gcc_objects" "runtime=cxx-pthread"
    sha256sum "$cc" "$cxx" "${BASH_SOURCE[0]}" "${profile_headers[@]}" "$gcc_objects/libgcc.mvars"
} > "$build_root/.configuration.next"

if ! cmp -s "$build_root/.configuration.next" "$build_root/.configuration"; then
    rm -rf "$build_root/newlib" "$build_root/libgcc" "$build_root/libstdcxx" "$prefix"
    mv "$build_root/.configuration.next" "$build_root/.configuration"
else
    rm -f "$build_root/.configuration.next"
fi

mkdir -p "$build_root/bin" "$build_root/logs" "$sysroot/lib"

write_drivers() {
    local use_sysroot=$1 driver executable

    for driver in gcc g++; do
        executable=$cc

        if [[ "$driver" == g++ ]]; then
            executable=$cxx
        fi

        {
            printf '#!/usr/bin/env bash\nexec %q ' "$executable"
            printf '%q ' "${arch_flags[@]}" -fno-pic -fno-pie -fno-stack-protector

            if [[ "$use_sysroot" == yes ]]; then
                printf '%q ' -nostdinc -isystem "$($cc -print-file-name=include)" -isystem "$sysroot/include"

                if [[ "$driver" == g++ ]]; then
                    printf '%q ' -nostdinc++
                fi
            fi

            printf '"$@"\n'
        } > "$build_root/bin/$driver"
        chmod +x "$build_root/bin/$driver"
    done
}

# Architecture flags live in the driver as well as the recorded recipe:
# libstdc++ configure temporarily replaces CXXFLAGS whilst probing atomics.
write_drivers no

if [[ ! -f "$build_root/newlib/.complete" ]]; then
    printf 'Building matching Newlib and libm\n'
    mkdir -p "$build_root/newlib"
    (
        cd "$build_root/newlib"
        "$newlib_source/configure" --target="$target" --prefix="$prefix" \
            --disable-multilib --disable-shared --disable-libgloss \
            --disable-newlib-supplied-syscalls --enable-newlib-multithread --enable-newlib-retargetable-locking \
            --disable-newlib-hw-misaligned-access \
            --enable-newlib-io-long-long --enable-newlib-io-c99-formats \
            --enable-newlib-io-long-double --enable-newlib-atexit-dynamic-alloc \
            CC_FOR_TARGET="$build_root/bin/gcc" CXX_FOR_TARGET="$build_root/bin/g++" \
            CFLAGS_FOR_TARGET="$newlib_flags"
        make -j"$jobs" all-target-newlib

        # Both registration and traversal need to know the allocator is
        # present, otherwise shutdown stops after the newest callback block.
        # Defining this globally would disable Newlib's own allocator instead.
        printf '%s\n' 'libc/stdlib/libc_a-__atexit.o libc/stdlib/libc_a-__call_atexit.o: CFLAGS += -DMALLOC_PROVIDED' > navy-atexit.mk
        rm -f "$target/newlib/libc/stdlib/libc_a-__atexit.o" "$target/newlib/libc/stdlib/libc_a-__call_atexit.o"
        make -C "$target/newlib" -f Makefile -f "$build_root/newlib/navy-atexit.mk" libc.a
        make install-target-newlib
        touch .complete
    ) > "$build_root/logs/newlib.log" 2>&1
fi

# Stock bare-metal Newlib intentionally has no directory API. The Navy adapter
# owns this interface, and libstdc++ must see it during configuration as well as
# when compiling applications.
cp "$profile/include/sys/dirent.h" "$sysroot/include/sys/dirent.h"
write_drivers yes

if [[ ! -f "$build_root/libgcc/.complete" ]]; then
    printf 'Building matching arithmetic helpers, unwinder and CRT objects\n'
    mkdir -p "$build_root/libgcc"
    (
        cd "$build_root/libgcc"
        "$gcc_source/libgcc/configure" --build="$build_host" --host="$target" \
            --target="$target" --with-cross-host="$build_host" --prefix="$prefix" \
            --disable-multilib --disable-shared "${gcc_options[@]}" \
            --disable-gcov --disable-tm-clone-registry --with-newlib \
            CC="$build_root/bin/gcc" CFLAGS="$common_flags"
        # The default 'all' target writes into gcc_objdir. Build named products
        # only: the existing compiler build is a read-only source of generated
        # target headers, and must never receive this profile's library objects.
        make -j"$jobs" gcc_objdir="$gcc_objects" \
            GCC_CFLAGS='-DIN_GCC -DCROSS_DIRECTORY_STRUCTURE' \
            libgcc.a crtbegin.o crtend.o
        cp libgcc.a crtbegin.o crtend.o "$sysroot/lib/"

        # Run GCC's frame registration before even priority global constructors.
        # The code and its fini-array deregistration remain the matching CRT;
        # only its initialisation section is scheduled through Newlib's preinit.
        "${CROSS_COMPILE:-riscv64-unknown-elf-}objcopy" \
            --rename-section .init_array=.preinit_array crtbegin.o "$sysroot/lib/navy-crtbegin.o"
        touch .complete
    ) > "$build_root/logs/libgcc.log" 2>&1
fi

if [[ ! -f "$build_root/libstdcxx/.complete" ]]; then
    printf 'Building matching libstdc++ and C++ ABI support\n'
    mkdir -p "$build_root/libstdcxx"
    (
        cd "$build_root/libstdcxx"
        # Navy provides fcntl, but has no executable-name query or *at syscalls.
        # Bare-metal configure cannot link OS probes, and declarations alone do
        # not establish that Newlib's optional syscall backends exist.
        ac_cv_func_fcntl=yes ac_cv_func_getexecname=no \
        glibcxx_cv_openat=no glibcxx_cv_unlinkat=no \
        "$gcc_source/libstdc++-v3/configure" --build="$build_host" --host="$target" \
            --target="$target" --with-cross-host="$build_host" --prefix="$prefix" \
            --with-gxx-include-dir="$sysroot/include/c++/$version" --with-newlib \
            --disable-multilib --disable-shared --enable-static \
            "${gcc_options[@]}" --enable-libstdcxx-threads \
            --disable-libstdcxx-pch --disable-libstdcxx-backtrace \
            --disable-libstdcxx-filesystem-ts \
            --enable-clocale=generic --with-libstdcxx-lock-policy=mutex \
            CC="$build_root/bin/gcc" CXX="$build_root/bin/g++" \
            CFLAGS="$common_flags" CXXFLAGS="$common_flags"
        make -j"$jobs"
        make install
        cp src/.libs/libstdc++.a libsupc++/.libs/libsupc++.a "$sysroot/lib/"
        touch .complete
    ) > "$build_root/logs/libstdcxx.log" 2>&1
fi

grep -q 'pthread_create' "$build_root/libgcc/gthr-default.h" || fail "libgcc lacks POSIX gthreads"
grep -q '^#define _GLIBCXX_HAS_GTHREADS 1' "$sysroot/include/c++/$version/$target/bits/c++config.h" ||
    fail "libstdc++ lacks POSIX gthreads"

if ! cmp -s "$build_root/.configuration" "$sysroot/build-manifest.txt"; then
    cp "$build_root/.configuration" "$sysroot/build-manifest.txt"
fi

printf 'C++ runtime sysroot: %s\n' "$sysroot"
