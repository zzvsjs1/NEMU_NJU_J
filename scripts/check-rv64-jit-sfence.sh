#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
nemu=${1:-"$script_dir/../nemu/build/riscv64-nemu-interpreter"}
cross=${CROSS_COMPILE:-riscv64-unknown-elf-}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy

check_guest() {
  local name=$1 expected_fills=$2 expected_walks=$3 disabled log
  shift 3
  "${cross}gcc" -march=rv64i_zicsr -mabi=lp64 -nostdlib -Wl,-Ttext=0x80000000 \
    "$@" "$script_dir/fixtures/rv64-jit-sfence.S" -o "$work/$name.elf"
  "${cross}objcopy" -O binary -j .text "$work/$name.elf" "$work/$name.bin"

  for disabled in 1 0; do
    log="$work/$name-$disabled.log"
    if ! NEMU_DISABLE_JIT=$disabled NEMU_JIT_STATS=1 timeout 10s "$nemu" -b "$work/$name.bin" >"$log" 2>&1 ||
        ! grep -q 'HIT GOOD TRAP' "$log"; then
      cat "$log" >&2
      return 1
    fi
  done

  local fills
  fills=$(sed -n 's/.*data TLB fills = \([0-9][0-9]*\).*/\1/p' "$log")
  if [[ $fills != "$expected_fills" ]]; then
    echo "$name expected $expected_fills data TLB fills, observed ${fills:-none} (requires RV64 JIT stats build)" >&2
    return 1
  fi
  if [[ $expected_walks != any ]]; then
    local walks
    walks=$(sed -n 's/.*data TLB hits = [0-9][0-9]*, misses = \([0-9][0-9]*\).*/\1/p' "$log")
    if [[ $walks != "$expected_walks" ]]; then
      echo "$name expected $expected_walks data TLB walks, observed ${walks:-none}" >&2
      return 1
    fi
  fi
}

# Count scoped evictions and refills at the native runtime boundary. The same
# immutable mappings must give identical architectural data under the interpreter.
check_guest scope 14 any -DSCOPE
check_guest superpages 8 5 -DSUPERPAGES
check_guest global 16 any -DROUNDS=4
check_guest page 7 any -DROUNDS=4 -DPAGE_FENCE
# Cycling through twice the primary capacity requires a new 4 KiB slot for
# every load, but only the first subpage needs a walk of the shared leaf.
check_guest mega-stream 1024 1 -DMEGA_STREAM -DROUNDS=2
check_guest giga-stream 1024 1 -DGIGA_STREAM -DROUNDS=2
check_guest same-slot 7 4 -DSAME_SLOT
check_guest read-only 1 any -DREAD_ONLY
check_guest clear-sum 1 any -DCLEAR_SUM
echo 'RV64 Sv39 fence scope and PMEM/MMIO checks passed'
