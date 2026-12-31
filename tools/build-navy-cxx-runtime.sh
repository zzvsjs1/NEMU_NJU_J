#!/usr/bin/env bash
set -euo pipefail

if [[ ${1:-} == --pthread ]]; then
    shift
fi

isa=${1-riscv64}
if (( $# > 1 )) || [[ ! $isa =~ ^(riscv32|riscv32e|riscv64)$ ]]; then
    printf 'usage: %s [--pthread] [riscv32 | riscv32e | riscv64]\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
exec bash "$root/navy-apps/scripts/runtime/build.sh" "$isa-cxx"
