#!/usr/bin/env bash
set -eu

cd "$(dirname -- "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/nemu-window.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT

# Supply just the RV64 device settings needed by this test. Leave the user's
# generated configuration and the emulator build directory untouched.
mkdir -p "$work/generated"
cat > "$work/generated/autoconf.h" <<'EOF'
#define CONFIG_ISA_riscv 1
#define CONFIG_ISA_riscv64 1
#define CONFIG_ISA64 1
#define CONFIG_RV64 1
#define CONFIG_MBASE (1u << 31)
#define CONFIG_MSIZE (128u << 20)
#define CONFIG_HAS_VGA 1
#define CONFIG_VGA_SHOW_SCREEN 1
#define CONFIG_HAS_MOUSE 1
#define CONFIG_VGA_CTL_MMIO VGACTL_ADDR
#define CONFIG_FB_ADDR FB_ADDR
EOF

for size in 400x300 800x600; do
    cc -std=gnu17 -O2 -Wall -Werror -ffunction-sections -fdata-sections \
        -I"$work" -Inemu/include -Inemu/src/isa/riscv64/include \
        -D__GUEST_ISA__=riscv64 -D"CONFIG_VGA_SIZE_$size=1" \
        tools/nemu-window-resize-test.c -Wl,--gc-sections,--wrap=SDL_RenderPresent \
        -lSDL2 -o "$work/window"
    SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software "$work/window"
done
