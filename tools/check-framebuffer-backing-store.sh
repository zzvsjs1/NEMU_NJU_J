#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname -- "${BASH_SOURCE[0]}")/.."

# The fixture checks actual pixels, capture counts and the independence of
# display and audio focus without requiring a running guest or host display.
make -s -C nanos-lite/tests/devices test
