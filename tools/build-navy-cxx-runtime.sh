#!/usr/bin/env bash
set -euo pipefail

if [[ ${1:-} == --pthread ]]; then
    shift
fi

if (( $# )); then
    printf 'usage: %s [--pthread]\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
exec bash "$root/navy-apps/scripts/runtime/build.sh" riscv64-cxx
