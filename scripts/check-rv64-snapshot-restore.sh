#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Use the production snapshot and PMEM code with a small independent RV64
# configuration. No guest toolchain or shared NEMU build directory is needed.
mkdir -p "$work/include/generated"
cat >"$work/include/generated/autoconf.h" <<'EOF'
#define CONFIG_ISA_riscv64 1
#define CONFIG_ISA64 1
#define CONFIG_RV64 1
#define CONFIG_MBASE 0x80000000
#define CONFIG_MSIZE 0x2000
EOF

"${CC:-cc}" -std=gnu11 -O2 -Wall -Wextra -Werror -ffunction-sections -fdata-sections \
  -I"$work/include" -I"$root/nemu/include" -I"$root/nemu/src/isa/riscv32/include" \
  -D__GUEST_ISA__=riscv64 "$root/scripts/fixtures/rv64-snapshot-restore.c" \
  "$root/nemu/src/utils/snapshot.c" "$root/nemu/src/memory/"{paddr,atomic}.c \
  -Wl,--gc-sections,--wrap=fclose -o "$work/check"
"$work/check" "$work/snapshot"
