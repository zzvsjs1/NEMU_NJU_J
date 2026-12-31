#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
source "$repo_root/navy-apps/scripts/runtime/versions.mk"
python3 "$repo_root/tools/test_check_navy_cxx_elf.py"
bash "$repo_root/tools/build-navy-cxx-runtime.sh" "$@"

if [[ ${1:-} == --pthread ]]; then
    shift
fi
isa=${1-riscv64}
directory=NAVY_CXX_DIR_$isa
sysroot="${NAVY_CXX_BUILD_DIR:-$repo_root/navy-apps/runtime/cxx/build}/${!directory}/sysroot/$NAVY_TARGET"
export NAVY_CXX_SYSROOT="$sysroot"
archives=("$sysroot/lib/"{libc,libm,libstdc++,libsupc++,libgcc}.a)
python3 "$repo_root/tools/check-navy-cxx-elf.py" --isa "$isa" \
    "${archives[@]}" "$sysroot/lib/navy-crtbegin.o" "$sysroot/lib/crtend.o"

# Exercise both the original single-thread application and actual std::thread
# workers against exactly the same libraries.
for workload in cpp-runtime-test cpp-thread-test; do
    GUEST_TOOLCHAIN_WORKLOAD="$workload" bash "$repo_root/tools/check-guest-toolchain.sh" "$isa"
done
