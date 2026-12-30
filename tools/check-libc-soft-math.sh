#!/usr/bin/env bash
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
# The toolchain probe runs the numerical tests under Nanos-lite. Inspect the
# same executable so that library members pulled in by the linker are covered.
if (( $# == 0 )); then
    export GUEST_TOOLCHAIN_WORKLOAD=toolchain-test
    exec bash tools/check-guest-toolchain.sh riscv32
fi

source tools/test-workspace.sh
setup_test_workspace nemu-libc-soft-math

export LC_ALL=C
prefix=${CROSS_COMPILE-riscv64-unknown-elf-}
binary=$1
"${prefix}readelf" -hA "$binary" > "$test_dir/headers"
"${prefix}nm" --defined-only "$binary" > "$test_dir/symbols"
"${prefix}objdump" -d --no-show-raw-insn "$binary" > "$test_dir/disassembly"

if ! grep -Eq 'Flags: +0x0(,|$)' "$test_dir/headers" ||
   ! grep -Eq 'Tag_RISCV_arch: +"rv32i[0-9]+p[0-9]+_m[0-9]+p[0-9]+_a[0-9]+p[0-9]+(_(zicsr|zifencei|zmmul|zaamo|zalrsc)[0-9]+p[0-9]+)*"' "$test_dir/headers"; then
    echo "Expected a soft-float RV32IMA executable" >&2
    cat "$test_dir/headers" >&2
    exit 1
fi

for symbol in check_soft_math sin sqrt __muldf3 __divdf3; do
    if ! grep -Eq " [TtW] $symbol$" "$test_dir/symbols"; then
        echo "Missing guest maths symbol: $symbol" >&2
        exit 1
    fi
done

# Among the allowed integer instructions only the fences start with 'f'.
awk '$1 ~ /^[[:xdigit:]]+:$/ && $2 ~ /^f/ && $2 !~ /^fence/ {
    print "Unexpected floating-point instruction:", $0
    failed = 1
}
END { exit failed }' "$test_dir/disassembly" >&2

echo "RV32 soft math numerical and instruction checks passed"
