#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
python3 "$repo_root/tools/test_check_navy_cxx_elf.py"
bash "$repo_root/tools/build-navy-cxx-runtime.sh"

sysroot="${NAVY_CXX_BUILD_DIR:-$repo_root/navy-apps/runtime/cxx/build}/sysroot/riscv64-unknown-elf"
export NAVY_CXX_SYSROOT="$sysroot"
python3 "$repo_root/tools/check-navy-cxx-elf.py" \
    "$sysroot/lib/libc.a" "$sysroot/lib/libm.a" \
    "$sysroot/lib/libstdc++.a" "$sysroot/lib/libsupc++.a" "$sysroot/lib/libgcc.a" \
    "$sysroot/lib/navy-crtbegin.o" "$sysroot/lib/crtend.o"

# The common runner supplies a private writable image and restores the selected
# NEMU configuration. Kernel and legacy C-library builds retain their profile.
GUEST_TOOLCHAIN_WORKLOAD=cpp-runtime-test bash "$repo_root/tools/check-guest-toolchain.sh" riscv64
