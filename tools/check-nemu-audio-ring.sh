#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname -- "${BASH_SOURCE[0]}")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/nemu-audio.XXXXXXXX")
trap 'rm -f "$work/test_audio_ring"; rmdir "$work"' EXIT

read -ra flags <<< "$(sdl2-config --cflags)"
read -ra libs <<< "$(sdl2-config --libs)"
"${CC:-cc}" -std=gnu17 -g -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Inanos-lite/tests/stubs -Inemu/include \
    "${flags[@]}" nanos-lite/tests/devices/test_audio_ring.c "${libs[@]}" -o "$work/test_audio_ring"
"$work/test_audio_ring"
