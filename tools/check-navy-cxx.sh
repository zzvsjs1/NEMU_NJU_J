#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
source "$repo_root/navy-apps/scripts/runtime/versions.mk"
if [[ ${1:-} == --pthread ]]; then
    shift
fi
if (( $# > 1 )); then
    printf 'usage: %s [--pthread] [all | riscv32 | riscv32e | riscv64]\n' "$0" >&2
    exit 2
fi
if [[ ${1:-} == all ]]; then
    set -- riscv32 riscv32e riscv64
fi

python3 "$repo_root/tools/test_check_navy_cxx_elf.py"
for isa in "${@-riscv64}"; do
    bash "$repo_root/tools/build-navy-cxx-runtime.sh" "$isa"
    directory=NAVY_CXX_DIR_$isa
    sysroot="${NAVY_CXX_BUILD_DIR:-$repo_root/navy-apps/runtime/cxx/build}/${!directory}/sysroot/$NAVY_TARGET"
    export NAVY_CXX_SYSROOT="$sysroot"
    archives=("$sysroot/lib/"{libc,libm,libstdc++,libsupc++,libgcc}.a)
    python3 "$repo_root/tools/check-navy-cxx-elf.py" --isa "$isa" \
        "${archives[@]}" "$sysroot/lib/navy-crtbegin.o" "$sysroot/lib/crtend.o"

    # Exercise the application and thread tests against the same libraries.
    for workload in cpp-runtime-test cpp-thread-test; do
        GUEST_TOOLCHAIN_WORKLOAD="$workload" bash "$repo_root/tools/check-guest-toolchain.sh" "$isa"
    done
done
