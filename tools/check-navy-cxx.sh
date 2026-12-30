#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
python3 "$repo_root/tools/test_check_navy_cxx_elf.py"
bash "$repo_root/tools/build-navy-cxx-runtime.sh" "$@"

sysroot="${NAVY_CXX_BUILD_DIR:-$repo_root/navy-apps/runtime/cxx/build}/pthread/sysroot/riscv64-unknown-elf"
export NAVY_CXX_SYSROOT="$sysroot"
python3 "$repo_root/tools/check-navy-cxx-elf.py" \
    "$sysroot/lib/libc.a" "$sysroot/lib/libm.a" \
    "$sysroot/lib/libstdc++.a" "$sysroot/lib/libsupc++.a" "$sysroot/lib/libgcc.a" \
    "$sysroot/lib/navy-crtbegin.o" "$sysroot/lib/crtend.o"

# Exercise both the original single-thread application and actual std::thread
# workers against exactly the same libraries.
for workload in cpp-runtime-test cpp-thread-test; do
    GUEST_TOOLCHAIN_WORKLOAD="$workload" bash "$repo_root/tools/check-guest-toolchain.sh" riscv64
done
