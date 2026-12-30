#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname -- "${BASH_SOURCE[0]}")/../navy-apps"
export NAVY_HOME=$PWD
unset NWM_APP
work=$(mktemp -d "${TMPDIR:-/tmp}/minisdl-waits.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT

flags=(-std=gnu17 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare
       -D__ISA_NATIVE__ -D_GNU_SOURCE -pthread -Ilibs/libos/include -Ilibs/libndl/include -Ilibs/libminiSDL/include)
unit_flags=("${flags[@]}" -ffunction-sections -Wl,--gc-sections)
sdl=(libs/libminiSDL/src/{general,audio,event,timer}.c)

# Use the real SDL locks and worker with controlled NDL devices. The queue
# unit test includes audio.c to step the refill loop under the worker lock.
gcc "${unit_flags[@]}" tests/miniSDL-audio-unit-test.c libs/libminiSDL/src/general.c -o "$work/audio"
timeout 15s "$work/audio"
gcc "${unit_flags[@]}" tests/miniSDL-audio-video-pump-test.c \
    "${sdl[@]}" libs/libminiSDL/src/{video,file}.c -o "$work/video"
timeout 15s "$work/video"
gcc "${unit_flags[@]}" tests/miniSDL-wait-test.c "${sdl[@]}" -o "$work/wait"
timeout 15s "$work/wait"

# Exercise the actual mixer between the callback and the device queue.
# Build the bundled decoder separately from the warning-clean test code.
mixer=(-Ilibs/libSDL_mixer/include -Ilibs/libfixedptc/include -Ilibs/libvorbis/include)
gcc -std=gnu17 -O2 -D__ISA_NATIVE__ "${mixer[@]}" -c libs/libvorbis/src/stb_vorbis.c -o "$work/decoder.o"
for test in regression ogg-chunk; do
    gcc "${flags[@]}" "${mixer[@]}" "tests/miniSDL-mixer-$test-test.c" libs/libfixedptc/fixedptc.c \
        "$work/decoder.o" -lm -o "$work/mixer-$test"
    (cd .. && "$work/mixer-$test")
done

# Use the guest thread test with real pipes, NDL and the native preload backend.
make -s -C libs/libos ISA=native
gcc "${flags[@]}" tests/miniSDL-thread-test/main.c \
    libs/libndl/NDL.c "${sdl[@]}" libs/libminiSDL/src/{video,file}.c -o "$work/thread"
timeout 30s env SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=dummy DBUS_SESSION_BUS_ADDRESS=disabled \
    LD_PRELOAD="$NAVY_HOME/libs/libos/build/native.so" "$work/thread"
