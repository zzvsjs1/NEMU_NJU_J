#!/usr/bin/env bash
# Prepare the target headers that libgcc normally reads from a compiler build.
set -euo pipefail

cd -P -- "$(dirname -- "${BASH_SOURCE[0]}")"
script=$PWD/prepare-gcc.sh
source "$PWD/versions.mk"
version=$NAVY_VERSION
target=$NAVY_TARGET
cache=$(realpath -m "../../runtime/build/gcc-$version")
jobs=${JOBS:-8}
archive=gcc-$version.tar.xz
checksum=$NAVY_GCC_SHA256

mkdir -p "$cache"
cd "$cache"
exec 8>.prepare.lock
flock 8
recipe="$target $checksum $(sha256sum "$script")"
if [[ -f .prepared && $(<.prepared) == "$recipe" && -f obj/gcc/libgcc.mvars && -f src/libgcc/configure ]]; then
    exit 0
fi

rm -f .prepared
if [[ ! -f $archive ]]; then
    printf 'Fetching GNU GCC %s\n' "$version"
    trap 'rm -f "$archive.part"' EXIT
    curl --fail --show-error --silent --location --retry 3 \
        "https://ftp.gnu.org/gnu/gcc/gcc-$version/$archive" -o "$archive.part"
    printf '%s  %s\n' "$checksum" "$archive.part" | sha256sum --check
    mv "$archive.part" "$archive"
else
    printf '%s  %s\n' "$checksum" "$archive" | sha256sum --check
fi

printf 'Generating GCC target headers for %s\n' "$target"
rm -rf src obj
mkdir src obj
# libstdc++ and libiberty configure still require their testsuite Makefiles.
tar -xf "$archive" -C src --strip-components=1 \
    --exclude='*/gcc/testsuite' --exclude='*/libstdc++-v3/testsuite/*/*' \
    --exclude='*/gcc/po/*.po' --exclude='*/libgo'
(
    cd obj
    "$cache/src/configure" --target="$target" --disable-multilib --disable-shared \
        --enable-languages=c,c++ --with-newlib --disable-bootstrap --disable-werror \
        --disable-nls --without-headers --enable-tls --with-arch=rv64gc --with-abi=lp64d
    make -j"$jobs" configure-gcc all-build-libiberty all-libiberty
    # libgcc.mvars only exports make variables. Skip its driver prerequisites
    # since the installed cross compiler builds the target libraries.
    make -j"$jobs" -C gcc -o specs -o xgcc libgcc.mvars tconfig.h tm.h \
        options.h insn-constants.h insn-modes.h
) > prepare.log 2>&1
printf '%s\n' "$recipe" > .prepared
