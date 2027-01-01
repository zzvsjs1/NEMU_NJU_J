#!/usr/bin/env bash
# One source pair for every Navy ABI. Keep the C++ unwinder in a separate
# sysroot because it requires exception tables in Newlib itself.
set -euo pipefail
unset MAKEFLAGS MFLAGS MAKELEVEL MAKEOVERRIDES CC CXX CFLAGS CXXFLAGS CPPFLAGS LDFLAGS AR AS LD

cd -P -- "$(dirname -- "${BASH_SOURCE[0]}")/../.."
navy=$PWD
runtime=$navy/scripts/runtime
source "$runtime/versions.mk"
isa=${1:?expected riscv32, riscv32e or riscv64 with an optional -cxx suffix}
build_root=$navy/runtime/build/$isa
mode=pthread
common_flags='-O2 -ffunction-sections -fdata-sections'
case "${isa%-cxx}" in
    riscv32) arch_flags=(-march=rv32ima_zicsr -mabi=ilp32) ;;
    riscv32e) arch_flags=(-march=rv32ema_zicsr -mabi=ilp32e) ;;
    riscv64) arch_flags=(-march=rv64ima_zicsr_zifencei -mabi=lp64) ;;
    *) echo "Unsupported Navy runtime target: $isa" >&2; exit 2 ;;
esac

if [[ $isa == *-cxx ]]; then
    mode=cxx-pthread
    directory=NAVY_CXX_DIR_${isa%-cxx}
    build_root=${NAVY_CXX_BUILD_DIR:-"$navy/runtime/cxx/build"}/${!directory}
    arch_flags+=(-D__NAVY_CXX_RUNTIME__)
    common_flags+=' -g -fexceptions -funwind-tables'
fi

target=$NAVY_TARGET
version=$NAVY_VERSION
cache=$navy/runtime/build/gcc-$version
gcc_source=$cache/src
gcc_objects=$cache/obj/gcc
newlib_source=$navy/libs/libc/upstream
prefix=$build_root/sysroot
sysroot=$prefix/$target
jobs=${JOBS:-8}
cross=${CROSS_COMPILE:-$target-}
cc=$(command -v "${cross}gcc") || { echo "Missing ${cross}gcc" >&2; exit 1; }
cxx=$(command -v "${cross}g++") || { echo "Missing ${cross}g++" >&2; exit 1; }
libos=$navy/libs/libos
thread_config=$libos/include/navy/pthread_config.h
profile_headers=("$libos/sysroot/include/sys/dirent.h" "$libos/sysroot/include/syslog.h"
                 "$thread_config" "$libos/src/nanos_thread_limits.h")
arch_flags+=(-mcmodel=medany -mno-relax -mstrict-align -ftls-model=local-exec -include "$thread_config")
newlib_flags="$common_flags -D_POSIX_MODE -DREENTRANT_SYSCALLS_PROVIDED"
gcc_options=(--enable-threads=posix --enable-tls)
export gcc_cv_target_thread_file=posix

fail() {
    printf 'Navy runtime: %s\n' "$*" >&2
    exit 1
}

for driver in "$cc" "$cxx"; do
    [[ $("$driver" -dumpfullversion) == "$version" && $("$driver" -dumpmachine) == "$target" ]] ||
        fail "expected $target GCC $version, found $driver"
done
newlib_revision=$(bash "$runtime/newlib.sh")
mkdir -p "$build_root"
exec 9>"$build_root/.build.lock"
flock 9

{
    printf '%s\n' "runtime=$mode" "isa=$isa" "gcc=$version" "archive=$NAVY_GCC_SHA256" "newlib=$newlib_revision" "$common_flags" "${arch_flags[*]}"
    sha256sum "$cc" "$cxx" "$runtime/build.sh" "$runtime/prepare-gcc.sh" "$navy/scripts/libc/"{passwd.c,posix.h} "${profile_headers[@]}"
} > "$build_root/.configuration.next"

if cmp -s "$build_root/.configuration.next" "$sysroot/build-manifest.txt" &&
   [[ -f $sysroot/include/sys/dirent.h && -f $sysroot/include/newlib.h && -f $sysroot/lib/libc.a && -f $sysroot/lib/libm.a && -f $sysroot/lib/libgcc.a ]] &&
   [[ $mode == pthread || ( -f $sysroot/lib/libstdc++.a && -f $sysroot/lib/libsupc++.a && -f $sysroot/lib/navy-crtbegin.o && -f $sysroot/lib/crtend.o ) ]]; then
    rm -f "$build_root/.configuration.next"
    exit 0
fi

bash "$runtime/prepare-gcc.sh" || fail "GCC preparation failed, see $cache/prepare.log"
build_host=$("$gcc_source/config.guess")
trap 'result=$?; if (( result != 0 )); then printf "Runtime build failed. See %s/logs\n" "$build_root" >&2; fi' EXIT
rm -rf "$build_root/newlib" "$build_root/libgcc" "$build_root/libstdcxx" "$prefix"
mv "$build_root/.configuration.next" "$build_root/.configuration"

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
) > "$build_root/logs/newlib.log" 2>&1

# Stock bare-metal Newlib intentionally has no directory API. The Navy adapter
# owns this interface, and libstdc++ must see it during configuration as well as
# when compiling applications.
cp -R "$libos/sysroot/include/." "$sysroot/include/"
if [[ $mode == cxx-pthread ]]; then
    # <cstdlib> imports these C declarations with using. Newlib 4.6 omits
    # noexcept, which changes the C++ function pointer types. Adjust only
    # the installed copy and retain the original declarations for C.
    sed -i '
        /^int[[:space:]]*at_quick_exit(/i\
#if defined(__cplusplus) && __cplusplus >= 201103L\
int at_quick_exit(void (*)(void)) noexcept;\
[[noreturn]] void quick_exit(int) noexcept;\
#else
        /^[[:space:]]*quick_exit(int);/a\
#endif
    ' "$sysroot/include/stdlib.h"
    grep -q 'quick_exit(int) noexcept;' "$sysroot/include/stdlib.h" ||
        fail "missing Newlib quick exit declarations"
fi
# Retain Navy's existing System V terminal and login record layouts.
cp "$newlib_source/newlib/libc/sys/sysvi386/sys/"{termios,utmp}.h "$sysroot/include/sys/"
write_drivers yes

# The bare-metal target omits entire POSIX and Unix directories. Add the
# upstream routines whose backends Navy supplies, keeping syscall ownership
# in libos. The local passwd parser validates 16-bit IDs and uses thread-local
# result storage, unlike Newlib's generic getpwent implementation.
(
    cd "$build_root/newlib"
    libc=$newlib_source/newlib/libc
    mkdir extra
    for file in "$libc"/posix/{collate,collcmp,creat,fnmatch,glob,regcomp,regerror,regexec,regfree,scandir,execl,execle,execlp,execv,execvp,wordexp,wordfree,popen,ftw,nftw}.c \
                "$libc"/unix/{basename,dirname,getlogin,getut,pread,pwrite,sigset,ttyname,ttyname_r}.c \
                "$navy/scripts/libc/passwd.c"; do
        "$build_root/bin/gcc" $newlib_flags -std=gnu17 -D_LIBC -D_GNU_SOURCE -I"$libc/posix" \
            -include "$navy/scripts/libc/posix.h" -c "$file" -o "extra/$(basename "${file%.c}").o"
    done
    "${cross}ar" rcs "$sysroot/lib/libc.a" extra/*.o
) > "$build_root/logs/posix.log" 2>&1

printf 'Building matching arithmetic helpers, unwinder and CRT objects\n'
mkdir -p "$build_root/libgcc"
(
    cd "$build_root/libgcc"
    "$gcc_source/libgcc/configure" --build="$build_host" --host="$target" \
        --target="$target" --with-cross-host="$build_host" --prefix="$prefix" \
        --disable-multilib --disable-shared "${gcc_options[@]}" \
        --disable-gcov --disable-tm-clone-registry --with-newlib \
        CC="$build_root/bin/gcc" CFLAGS="$common_flags"
    # Use only named products so concurrent ABIs never install into the
    # shared header cache. Newlib is now available despite --without-headers
    # during GCC configuration, so clear its bootstrap inhibition flag.
    make -j"$jobs" gcc_objdir="$gcc_objects" \
        GCC_CFLAGS='-DIN_GCC -DCROSS_DIRECTORY_STRUCTURE' INHIBIT_LIBC_CFLAGS= \
        libgcc.a crtbegin.o crtend.o
    cp libgcc.a crtbegin.o crtend.o "$sysroot/lib/"

    # Run GCC's frame registration before even priority global constructors.
    # The code and its fini-array deregistration remain the matching CRT;
    # only its initialisation section is scheduled through Newlib's preinit.
    "${cross}objcopy" \
        --rename-section .init_array=.preinit_array crtbegin.o "$sysroot/lib/navy-crtbegin.o"
) > "$build_root/logs/libgcc.log" 2>&1

if [[ $mode == cxx-pthread ]]; then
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
    ) > "$build_root/logs/libstdcxx.log" 2>&1
fi

grep -q 'pthread_create' "$build_root/libgcc/gthr-default.h" || fail "libgcc lacks POSIX gthreads"
if [[ $mode == cxx-pthread ]]; then
    grep -q '^#define _GLIBCXX_HAS_GTHREADS 1' "$sysroot/include/c++/$version/$target/bits/c++config.h" ||
        fail "libstdc++ lacks POSIX gthreads"
fi

# Retain only the installed libraries, manifest and logs after a successful build.
rm -rf "$build_root/newlib" "$build_root/libgcc" "$build_root/libstdcxx" "$build_root/bin"
cp "$build_root/.configuration" "$sysroot/build-manifest.txt"
printf 'Navy %s sysroot: %s\n' "$isa" "$sysroot"
