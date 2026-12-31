#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname -- "${BASH_SOURCE[0]}")/.."

# The fixture checks pixels, capture counts and audio on foreground changes
# without requiring a running guest or host display.
make -s -C nanos-lite/tests/devices test
