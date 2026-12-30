#!/usr/bin/env bash
# Exercise generated Kconfig values against the MMIO device, leaving the
# developer's active configuration and generated headers untouched.
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
unset KCONFIG_CONFIG KCONFIG_AUTOHEADER KCONFIG_AUTOCONFIG NEMU_NET NEMU_TAP NEMU_NET_MAC
ln -s "$root"/{Kconfig,src} .
mkdir kconfig
ln -s "$root"/tools/kconfig/{Makefile,*.c,*.h,*.l,*.y} kconfig/
make -s -C kconfig NAME=conf NEMU_HOME="$root"

configure() {
    printf '%s\n' CONFIG_DEVICE=y "$@" > preset
    kconfig/build/conf -s --defconfig=preset Kconfig
    kconfig/build/conf -s --syncconfig Kconfig
}

build_device() {
    local test=$1
    shift
    "${CXX:-g++}" -std=c++17 -Iinclude -I"$root/include" "$@" "$root/tests/net/$test.cc" "$root/src/device/net.cc" -o device
}

configure
grep -qx 'CONFIG_HAS_AUDIO=y' .config
grep -qx '# CONFIG_AUDIO_DUMMY is not set' .config
build_device test_net
./device absent
NEMU_NET=loopback ./device loopback

configure CONFIG_NET_DEFAULT_LOOPBACK=y
build_device test_net
./device loopback
NEMU_NET=off ./device absent
NEMU_NET= ./device absent

# Even an inherited environment setting cannot activate a disabled NIC.
configure '# CONFIG_HAS_NET is not set'
build_device test_net
NEMU_NET=loopback ./device absent

# A configured backend must not silently disappear if support is missing.
configure CONFIG_NET_DEFAULT_SLIRP=y
build_device test_net
if ./device absent 2>missing.log; then
    echo 'Expected a missing libslirp diagnostic' >&2
    exit 1
fi
grep -q 'NEMU_NET=slirp.*libslirp' missing.log
NEMU_NET=loopback ./device loopback

if [[ $(uname -s) == Linux ]]; then
    configure CONFIG_NET_DEFAULT_TAP=y 'CONFIG_NET_TAP="tap0"' 'CONFIG_NET_MAC="02:1a:2b:3c:4d:5e"'
    build_device test_tap_device -DNEMU_HAS_TAP=1
    ./device 2>tap.log
    grep -iFxq 'NEMU TAP tap0 MAC 02:1a:2b:3c:4d:5e' tap.log
fi

echo 'NET CONFIG PASS'
