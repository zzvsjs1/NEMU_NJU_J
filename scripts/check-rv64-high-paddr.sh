#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
nemu=${1:-"$script_dir/../nemu/build/riscv64-nemu-interpreter"}
cross=${CROSS_COMPILE:-riscv64-unknown-elf-}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ulimit -c 0

check() {
  local name=$1 access=$2 address=$3 disabled log status
  shift 3
  "${cross}gcc" -march=rv64i_zicsr -mabi=lp64 -nostdlib -Wl,-Ttext=0x80000000 \
    "$@" "$script_dir/fixtures/rv64-high-paddr.S" -o "$work/$name.elf"
  "${cross}objcopy" -O binary -j .text "$work/$name.elf" "$work/$name.bin"

  for disabled in 0 1; do
    log="$work/$name-$disabled.log"
    # An unmapped bus access is fatal on this board. Check the full address so
    # that rejection of a later access cannot hide an earlier aliased PTE read.
    status=0
    { SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy NEMU_DISABLE_JIT=$disabled \
        timeout 10s "$nemu" -b "$work/$name.bin" || status=$?; } >"$log" 2>&1
    if [[ $status != 134 ]] ||
        ! grep -Eq "I/O $access access at 0x0*$address is out of bound" "$log"; then
      cat "$log" >&2
      echo "$name (NEMU_DISABLE_JIT=$disabled): expected rejection at 0x$address" >&2
      return 1
    fi
  done
}

check bare-load    load  180000100 -DDIRECT
check bare-store   store 180000100 -DDIRECT -DSTORE
check bare-fetch   load  180000100 -DDIRECT -DFETCH
check m-mode-load  load  180000100 -DDIRECT -DM_MODE_SV39
check m-mode-store store 180000100 -DDIRECT -DM_MODE_SV39 -DSTORE
check m-mode-fetch load  180000100 -DDIRECT -DM_MODE_SV39 -DFETCH
check sv39-load    load  180000100
check sv39-store   store 180000100 -DSTORE
check sv39-fetch   load  180000100 -DFETCH
check sv39-root    load  180001010 -DHIGH_ROOT
check sv39-nonleaf load  180002000 -DHIGH_NONLEAF
echo 'RV64 high physical address checks passed with JIT enabled and disabled'
