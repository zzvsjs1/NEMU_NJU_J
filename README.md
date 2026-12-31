# NEMU Full System Emulator

English · [简体中文](README.zh-CN.md)

This fork of [Nanjing University's NEMU](https://github.com/NJU-ProjectN/nemu)
includes the emulator, the Nanos-lite kernel and the Navy applications.
The [Nanos-lite scheduler and threaded runtime](nanos-lite/THREADS.md)
target RV32, RV32E+A and RV64. Guest x86 (IA-32) and MIPS32 ports are future work.

- Run RV32 and RV64 code with optional JIT compilation on x86-64 hosts.
- Step through instructions, inspect registers and memory, or compare execution with DiffTest.
- Run graphical applications with keyboard, mouse, audio and a FAT32 disk.

## Quick start

On Linux or WSL, install Git, GNU Make, GCC, G++, Flex, Bison and the development
packages for SDL2, readline and ncurses. Run these commands in Bash from the repository
root. The preset replaces `nemu/.config`. The first build fetches Berkeley SoftFloat.

```bash
source scripts/setup-env.sh
make -C nemu riscv64-am-sdl_defconfig
SDL_VIDEODRIVER=dummy make -C nemu -j4 run
```

Look for **HIT GOOD TRAP**. The built-in RV64 test writes a value to memory, reads it
back and exits. It needs no guest image or cross-compiler.

## Start NavyMusicPlayer

Continue in the same shell with a working SDL display, Python 3 (available as
`python` and `python3`) and a [RISC-V toolchain](navy-apps/tests/toolchain-test/README.md).
Use GCC 16.1.0 with the prefix `riscv64-unknown-elf-`. The first guest build
fetches the GCC source archive from GNU and Newlib 4.6.0 from GitHub.
Some application dependencies use SSH.

**Back up guest data first.** `update` replaces the disk image and
[recreates several directories](navy-apps/README.md#file-system-image) under `navy-apps/fsimg/`.
Copy your music into `navy-apps/fsimg/share/music/` before building the image.

```bash
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=NavyMusicPlayer FS_MODE=fat32 NEMUFLAGS=-b update run
```

Nanos-lite starts [NavyMusicPlayer](navy-apps/apps/NavyMusicPlayer/README.md) directly.
To restart without replacing the image, omit `update`.

To save these settings, run `make -C nanos-lite menuconfig`. Choose **RV64**,
**Single Navy application or test** and **FAT32**. Enter `NavyMusicPlayer` as
the programme name. Check the settings with `make -C nanos-lite showconfig`.
The [kernel configuration](nanos-lite/README.md#kernel-configuration) is independent
of NEMU. Enable lwIP in the kernel and select the Ethernet backend in NEMU.

## Documentation

| Guide | What you'll find |
| --- | --- |
| [CPU and JIT](guide/execution.md) | Instruction sets, floating point, exceptions and JIT settings |
| [Scheduling and threads](nanos-lite/THREADS.md) | Foreground and background CPU shares, pthread, TLS and single-process checks |
| [Devices](guide/devices.md) | Display, input, clocks, sound, disks and Ethernet |
| [Navy](navy-apps/README.md) | Build an application, run it on Linux or install it in a guest |
| [Benchmarks](guide/benchmarks.md) | Reproduce and interpret the recorded measurements |

[NWM](navy-apps/apps/nwm/README.md) and [NTerm](navy-apps/apps/nterm/README.md)
are no longer maintained. Their source and protocol notes remain available for reference.

## Licence

NEMU uses [Mulan PSL v2](LICENSE). Third-party components retain their own licences,
including the [player's bitmap fonts](navy-apps/apps/NavyMusicPlayer/assets/OFL.txt)
and [FLAC decoder](navy-apps/apps/NavyMusicPlayer/assets/COPYING.Xiph).
