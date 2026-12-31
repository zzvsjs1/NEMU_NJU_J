#!/usr/bin/env bash
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
source "$root/tools/test-workspace.sh"
setup_test_workspace nanos-config
cd "$test_dir"
mkdir src
ln -s "$root"/nanos-lite/{Makefile,Kconfig} .
export NEMU_HOME="$root/nemu"
unset AM_HOME NAVY_HOME NANOS_INIT NANOS_SCHED NANOS_SCHED_STATS NANOS_NET FS_MODE STRACE NEMU_SCHED_HZ
export ARCH=riscv32-nemu

check_settings() {
    local setting
    for setting in "$@"; do
        if ! grep -Fxq -- "$setting" settings; then
            printf 'Expected %s in the effective settings\n' "$setting" >&2
            cat settings >&2
            exit 1
        fi
    done
}

# A checkout without a saved configuration still honours the environment.
env -u ARCH make -s showconfig > settings
check_settings ARCH=riscv64-nemu
make -s showconfig > settings
check_settings ARCH=riscv32-nemu NANOS_INIT=games NANOS_NET=0 FS_MODE=fat32
test ! -e .config

make -s defconfig
make -s showconfig > settings
check_settings ARCH=riscv64-nemu NANOS_INIT=games NANOS_NET=0 FS_MODE=fat32 \
    NANOS_SCHED=fair NANOS_SCHED_STATS=0 STRACE=0 NEMU_SCHED_HZ=250

cat > .config <<'CONFIG'
CONFIG_NANOS_ARCH_RV32E=y
CONFIG_NANOS_BOOT_SINGLE=y
CONFIG_NANOS_PROGRAM="net-api"
CONFIG_NANOS_FS_FLAT=y
CONFIG_NANOS_NET=y
CONFIG_NANOS_SCHED_FOREGROUND=y
CONFIG_NANOS_HZ_125=y
CONFIG_NANOS_SCHED_STATS=y
CONFIG_NANOS_STRACE=y
CONFIG
make -s olddefconfig
make -s showconfig > settings
check_settings ARCH=riscv32e-nemu NANOS_INIT=net-api NANOS_NET=1 FS_MODE=flat \
    NANOS_SCHED=foreground NANOS_SCHED_STATS=1 STRACE=1 NEMU_SCHED_HZ=125
test ! -e include

cp .config saved
make -s ARCH=riscv64-nemu NANOS_INIT=hello NANOS_NET=0 NEMU_SCHED_HZ=60 showconfig > settings
check_settings ARCH=riscv64-nemu NANOS_INIT=hello NANOS_NET=0 NEMU_SCHED_HZ=60
make -s clean
cmp saved .config
if make -s defconfig update > settings 2>&1; then
    echo 'Configuration and build targets must run separately' >&2
    exit 1
fi
grep -q 'separately' settings
cmp saved .config

# A programme name is passed to both the C compiler and a recursive make.
sed -i 's/"net-api"/"bad name"/' .config
if make -s showconfig > settings 2>&1; then
    echo 'Invalid programme name accepted' >&2
    exit 1
fi
grep -q 'NANOS_PROGRAM' settings

# Saved settings override the environment. Missing settings use Kconfig defaults.
cat > .config <<'CONFIG'
CONFIG_NANOS_ARCH_RV32=y
CONFIG_NANOS_HZ_60=y
CONFIG
make -s olddefconfig
ARCH=riscv64-nemu NANOS_NET=1 make -s showconfig > settings
check_settings ARCH=riscv32-nemu NANOS_INIT=games NANOS_NET=0 NEMU_SCHED_HZ=60

make -s defconfig
make -s showconfig > settings
check_settings NANOS_INIT=games NANOS_NET=0
echo 'Nanos-lite configuration checks passed'
