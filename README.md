# NEMU Full System Emulator

English · [简体中文](README.zh-CN.md)

This fork of [Nanjing University's NEMU](https://github.com/NJU-ProjectN/nemu)
lets you boot Nanos-lite on an emulated RISC-V or IA-32 machine. It includes the
emulator, the kernel and the Navy applications that run on it.

- Run RV32, RV64 and IA-32 code with optional JIT compilation on x86-64 hosts.
- Step through instructions, inspect registers and memory, or compare execution with DiffTest.
- Run graphical applications with keyboard, mouse, audio and a FAT32 disk under [NWM](nanos-lite/NWM.md).

## Quick start

On Linux or WSL, install Git, GNU Make, GCC, G++, Flex, Bison and the development
packages for SDL2, readline and ncurses. Run these commands in Bash from the repository
root. The preset replaces `nemu/.config`. The first build fetches Berkeley SoftFloat.

```bash
source scripts/setup-env.sh
make -C nemu riscv64-am-sdl_defconfig
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy make -C nemu -j4 run
```

Look for **HIT GOOD TRAP**. The built-in RV64 test writes a value to memory, reads it
back and exits. It needs no guest image or cross-compiler.

## Start the desktop

Continue in the same shell with a working SDL display, Python 3 (available as
`python` and `python3`) and a [RISC-V toolchain](navy-apps/tests/toolchain-test/README.md).
The default prefix is `riscv64-unknown-elf-`. The first guest build fetches dependencies
from GitHub, including some over SSH.

**Back up guest data first.** `update` replaces the disk image and
[recreates several directories](navy-apps/README.md#file-system-image) under `navy-apps/fsimg/`.
FCEUX needs a ROM directory even if you leave it empty.

```bash
mkdir -p fceux-am/nes/rom
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b update run
```

Select **Terminal**, **FCEUX** or [NavyMusicPlayer](navy-apps/apps/NavyMusicPlayer/README.md).
Press **Alt+R** to reopen the launcher. To restart without replacing the image, omit `update`.

## Documentation

| Guide | What you'll find |
| --- | --- |
| [CPU and JIT](guide/execution.md) | Instruction sets, floating point, exceptions and JIT settings |
| [Devices](guide/devices.md) | Display, input, clocks, sound and disk access |
| [Navy](navy-apps/README.md) | Build an application, run it on Linux or install it in a guest |
| [Window manager](navy-apps/apps/nwm/README.md) | Keyboard shortcuts and the client protocol |
| [Benchmarks](guide/benchmarks.md) | Reproduce and interpret the recorded measurements |

## Licence

NEMU uses [Mulan PSL v2](LICENSE). Third-party components retain their own licences,
including the [player's bitmap fonts](navy-apps/apps/NavyMusicPlayer/assets/OFL.txt)
and [FLAC decoder](navy-apps/apps/NavyMusicPlayer/assets/COPYING.Xiph).
