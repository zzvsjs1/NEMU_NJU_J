#!/usr/bin/env bash
# Build matching headless emulators without replacing the active NEMU config.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
source tools/test-workspace.sh
setup_test_workspace mallocbench
prepare_guest_workspace am-kernels/benchmarks/mallocbench
unset NEMU_DISABLE_JIT NEMU_JIT_STATS NEMU_UPLINK CFLAGS
export LC_ALL=C

# The stock RV32 JIT preset also enables hot-path counters. Disable those in
# the private copy, matching RV64. Both targets use the same guest compiler.
sed -i 's/^CONFIG_RV32_JIT_STATS=y$/# CONFIG_RV32_JIT_STATS is not set/' \
    "$NEMU_HOME/configs/riscv32-am-headless-jit_defconfig"

bench="$test_dir/am-kernels/benchmarks/mallocbench"
for isa in riscv32 riscv64; do
    log="$test_dir/$isa.log"
    trap 'tail -40 "$log" >&2' ERR
    echo "Building $isa"
    make -s -C "$NEMU_HOME" "$isa-am-headless-jit_defconfig" >"$log" 2>&1
    grep -qx "CONFIG_RV${isa#riscv}_JIT=y" "$NEMU_HOME/.config"
    grep -qx "# CONFIG_RV${isa#riscv}_JIT_STATS is not set" "$NEMU_HOME/.config"
    make -s -j"${JOBS:-4}" -C "$NEMU_HOME" SC55_PREPARED=0 SCEMU_PREPARED=0 app >>"$log" 2>&1
    make -s -C "$bench" ARCH="$isa-nemu" image >>"$log" 2>&1
    "$NEMU_HOME/build/$isa-nemu-interpreter" -b "$bench/build/mallocbench-$isa-nemu.bin" >>"$log" 2>&1
    grep -q 'HIT GOOD TRAP' "$log"
    grep '^mallocbench ' "$log"
    # Both guests must execute identical requests and reach the same live
    # payload peak, even though the heap layout and elapsed time differ.
    sed -n -E 's/^mallocbench ([^ ]+ (trace=[^ ]+ ops=[0-9]+ allocs=[0-9]+|peak=[0-9]+)) .*/\1/p' \
        "$log" > "$test_dir/$isa.traces"
    test "$(wc -l < "$test_dir/$isa.traces")" -eq 6
    trap - ERR
done

diff -u "$test_dir/riscv32.traces" "$test_dir/riscv64.traces"
