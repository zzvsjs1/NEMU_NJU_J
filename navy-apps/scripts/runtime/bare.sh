#!/usr/bin/env bash
# Bare AM kernels cannot assume Newlib, TLS or the atomic extension. Build
# libgcc with the same GCC headers as Navy but with a freestanding ABI.
set -euo pipefail
unset MAKEFLAGS MFLAGS MAKELEVEL MAKEOVERRIDES CC CXX CFLAGS CXXFLAGS CPPFLAGS LDFLAGS AR AS LD

cd -P -- "$(dirname -- "${BASH_SOURCE[0]}")"
runtime=$PWD
source "$runtime/versions.mk"
case "$1" in
    riscv32-nemu)  flags='-march=rv32im_zicsr -mabi=ilp32' ;;
    riscv32e-nemu) flags='-march=rv32em_zicsr -mabi=ilp32e' ;;
    riscv32e-npc)  flags='-march=rv32e_zicsr -mabi=ilp32e' ;;
    *) echo "Unsupported AM target: $1" >&2; exit 2 ;;
esac
target=$NAVY_TARGET
cc=$(command -v "${CROSS_COMPILE:-$target-}gcc")
if [[ $("$cc" -dumpmachine) != "$target" || $("$cc" -dumpfullversion) != "$NAVY_VERSION" ]]; then
    echo "Expected $target GCC $NAVY_VERSION, found $cc" >&2
    exit 1
fi

root=$(realpath -m ../../runtime/build)
cache=$root/gcc-$NAVY_VERSION
mkdir -p "$root/bare-$1"
cd "$root/bare-$1"
exec 9>.build.lock
flock 9
recipe=$(sha256sum "$cc" "$runtime"/{bare.sh,prepare-gcc.sh,versions.mk})
if [[ -f libgcc.a && -f .built && $(<.built) == "$recipe" ]]; then
    exit 0
fi

bash "$runtime/prepare-gcc.sh"
host=$("$cache/src/config.guess")
work=$(mktemp -d "$PWD/obj.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
printf 'Building freestanding libgcc for %s\n' "$1"
(
    cd "$work"
    "$cache/src/libgcc/configure" --build="$host" --host="$target" --target="$target" \
        --with-cross-host="$host" --disable-multilib --disable-shared --disable-tls --disable-gcov --disable-tm-clone-registry \
        CC="$cc $flags -mno-relax -mcmodel=medany -mstrict-align" CFLAGS='-O2 -ffunction-sections -fdata-sections'
    make -j"${JOBS:-8}" gcc_objdir="$cache/obj/gcc" GCC_CFLAGS='-DIN_GCC -DCROSS_DIRECTORY_STRUCTURE' libgcc.a
) > build.log 2>&1
mv "$work/libgcc.a" libgcc.a
printf '%s\n' "$recipe" > .built
