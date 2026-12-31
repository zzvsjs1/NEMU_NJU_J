#!/usr/bin/env bash
# AM has no Newlib, TLS or thread runtime. Build GCC's static unwinder and
# freestanding C++ ABI for the same ISA and ABI as the guest.
set -euo pipefail
unset MAKEFLAGS MFLAGS MAKELEVEL MAKEOVERRIDES CC CXX CFLAGS CXXFLAGS CPPFLAGS LDFLAGS AR AS LD

cd -P -- "$(dirname -- "${BASH_SOURCE[0]}")"
runtime=$PWD
source "$runtime/versions.mk"
profile=${1:?expected an AM target with an optional -cxx suffix}
case "${profile%-cxx}" in
    riscv32-nemu)       flags='-march=rv32ima_zicsr -mabi=ilp32' ;;
    riscv32e-nemu)      flags='-march=rv32ema_zicsr -mabi=ilp32e' ;;
    riscv64-nemu)       flags='-march=rv64ima_zicsr_zifencei -mabi=lp64' ;;
    riscv32e-npc)       flags='-march=rv32e_zicsr -mabi=ilp32e' ;;
    *) echo "Unsupported AM target: $profile" >&2; exit 2 ;;
esac
target=$NAVY_TARGET
cross=${CROSS_COMPILE:-$target-}
cc=$(command -v "${cross}gcc")
drivers=("$cc")
crt=()
products=(libgcc.a)
if [[ $profile == *-cxx ]]; then
    cxx=$(command -v "${cross}g++")
    drivers+=("$cxx")
    crt=(crtbegin.o crtend.o)
    products+=(libsupc++.a "${crt[@]}")
fi

for driver in "${drivers[@]}"; do
    if [[ $("$driver" -dumpmachine) != "$target" || $("$driver" -dumpfullversion) != "$NAVY_VERSION" ]]; then
        echo "Expected $target GCC $NAVY_VERSION, found $driver" >&2
        exit 1
    fi
done

root=$(realpath -m ../../runtime/build)
cache=$root/gcc-$NAVY_VERSION
mkdir -p "$root/bare-$profile"
cd "$root/bare-$profile"
exec 9>.build.lock
flock 9
recipe=$(sha256sum "${drivers[@]}" "$runtime"/{bare.sh,prepare-gcc.sh,versions.mk})
cache_complete() {
    local product
    for product in "${products[@]}"; do
        [[ -s $product ]] || return 1
    done
}

if [[ -f .built && $(<.built) == "$recipe" ]] && cache_complete; then
    exit 0
fi

bash "$runtime/prepare-gcc.sh"
host=$("$cache/src/config.guess")
work=$(mktemp -d "$PWD/obj.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
trap 'echo "AM runtime build failed. See $PWD/build.log" >&2' ERR
flags+=' -mno-relax -mcmodel=medany -mstrict-align -fno-pic -fno-stack-protector'
common='-O2 -ffunction-sections -fdata-sections'
options=(--build="$host" --host="$target" --target="$target" --with-cross-host="$host"
         --disable-multilib --disable-shared --disable-tls)
export gcc_cv_target_thread_file=single
printf 'Building freestanding GCC runtime for %s\n' "$profile"
(
    cd "$work"
    # With shared libraries disabled GCC includes the DWARF unwinder in
    # libgcc.a. Only C++ applications need its frame registration objects.
    "$cache/src/libgcc/configure" "${options[@]}" --disable-threads --disable-gcov --disable-tm-clone-registry \
        CC="$cc $flags" CFLAGS="$common"
    make -j"${JOBS:-8}" gcc_objdir="$cache/obj/gcc" GCC_CFLAGS='-DIN_GCC -DCROSS_DIRECTORY_STRUCTURE' libgcc.a "${crt[@]}"

    if [[ $profile == *-cxx ]]; then
        # Priority zero runs first at startup and last at shutdown, keeping
        # unwind records registered across every guest callback.
        "${cross}objcopy" --rename-section .init_array=.preinit_array.00000 \
            --rename-section .fini_array=.fini_array.00000 crtbegin.o
        mkdir cxx
        cd cxx
        # A static emergency pool avoids claiming the AM heap before main.
        # The cross compiler can see Newlib declarations. AM has no OS
        # backends for these calls and configure cannot run link probes.
        ac_cv_func_fcntl=no ac_cv_func_getexecname=no glibcxx_cv_openat=no glibcxx_cv_unlinkat=no \
        "$cache/src/libstdc++-v3/configure" "${options[@]}" --without-headers \
            --disable-hosted-libstdcxx --disable-libstdcxx-threads --disable-libstdcxx-pch \
            --disable-libstdcxx-backtrace --enable-libstdcxx-static-eh-pool \
            CC="$cc $flags" CXX="$cxx $flags" CFLAGS="$common" CXXFLAGS="$common -fexceptions -frtti"
        make -j"${JOBS:-8}" -C include
        make -j"${JOBS:-8}" -C libsupc++ libsupc++.la
        cp libsupc++/.libs/libsupc++.a "$work/"
    fi
) > build.log 2>&1

for product in "${products[@]}"; do
    mv "$work/$product" "$product"
done
printf '%s\n' "$recipe" > .built
