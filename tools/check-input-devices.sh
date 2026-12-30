#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname -- "${BASH_SOURCE[0]}")/.."
export NAVY_HOME="$PWD/navy-apps"
unset NWM_APP
work=$(mktemp -d "${TMPDIR:-/tmp}/navy-input.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT

make -s -C nanos-lite/tests/fs-ipc test

# Use the original AM header directly so a clean checkout needs no generated links.
ndl=(-std=gnu17 -Wall -Wextra -Werror -D__ISA_NATIVE__ -I"$NAVY_HOME/libs/libos/include"
     -I"$NAVY_HOME/libs/libndl/include" "$NAVY_HOME/libs/libndl/NDL.c")
gcc "${ndl[@]}" -D__NAVY__ -DARCH_H='"navy.h"' -Iabstract-machine/am/include \
    -I"$NAVY_HOME/libs/libam/include" "$NAVY_HOME/libs/libam/src/ioe.c" \
    "$NAVY_HOME/tests/ndl-input-test.c" -o "$work/input"
"$work/input"

gcc "${ndl[@]}" "$NAVY_HOME/tests/ndl-nwm-routing-test.c" -o "$work/routing"
"$work/routing"

g++ -std=gnu++23 -O2 -D__ISA_NATIVE__ -I"$NAVY_HOME/libs/libos/include" \
    -I"$NAVY_HOME/libs/libndl/include" -I"$NAVY_HOME/libs/libbdf/include" \
    -I"$NAVY_HOME/apps/nwm/include" "$NAVY_HOME/tests/nwm-redraw-test.cpp" \
    "$NAVY_HOME"/apps/nwm/src/{window,events,wm}.cpp -Wl,--wrap=open -o "$work/redraw"
"$work/redraw"

make -s -C "$NAVY_HOME/libs/libos" ISA=native
g++ -std=c++23 -O2 -Wall -Wextra -Werror -D__ISA_NATIVE__ -I"$NAVY_HOME/libs/libos/include" \
    "$NAVY_HOME/tests/native-input-test.cpp" -lSDL2 -o "$work/native"
for driver in dummy offscreen; do
    timeout 15s env SDL_VIDEODRIVER="$driver" DBUS_SESSION_BUS_ADDRESS=disabled \
        LD_PRELOAD="$NAVY_HOME/libs/libos/build/native.so" "$work/native"
done
