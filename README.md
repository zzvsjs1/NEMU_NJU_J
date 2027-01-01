# NEMU Full System Emulator

English · [简体中文](README.zh-CN.md)

This project is based on [Nanjing University's NEMU](https://github.com/NJU-ProjectN/nemu).
It provides a full-system emulator for running, debugging and profiling RISC-V
software. This repository integrates the emulator, AbstractMachine (AM), the
Nanos-lite kernel and the Navy runtime, applications and test suites.

Bare-metal programs use AM directly. Navy applications run in user space and
make system calls to Nanos-lite, which uses AM to access the emulated hardware.
This makes it possible to trace file access, graphics updates and network
traffic from the application through the kernel to the device registers.

## Documentation

| Component | Role | Documentation |
| --- | --- | --- |
| [NEMU](nemu/README.md) | Emulates the CPU, memory and devices. The interpreter supports watchpoints and DiffTest. | [CPU and JIT](guide/execution.md) · [Devices](guide/devices.md) · [Checks](guide/execution.md#checks-and-cleanup) |
| [AbstractMachine](abstract-machine/) | Provides the interfaces for booting guest code, handling traps, managing virtual memory and accessing devices. | [Build targets and ABIs](guide/execution.md#choose-a-build) |
| [AM kernels](am-kernels/) | Standalone tests and benchmarks for CPU execution and memory allocation. | [klib allocator tests](am-kernels/tests/cpu-tests/README.md) · [MallocBench](am-kernels/benchmarks/mallocbench/README.md) · [JIT benchmarks](guide/benchmarks.md) |
| [Nanos-lite](nanos-lite/) | Loads ELF programs, manages address spaces, schedules threads and provides file and socket operations. | [Kernel configuration](nanos-lite/README.md#kernel-configuration) · [Processes and IPC](nanos-lite/IPC.md) · [Scheduling and threads](nanos-lite/THREADS.md) |
| [Navy](navy-apps/) | Provides user-space libraries, applications and tests. Applications can also run natively on Linux. | [Applications and images](navy-apps/README.md) · [C++23 runtime](navy-apps/runtime/cxx/README.md) · [POSIX threads](navy-apps/libs/libos/src/pthread/README.md) |

The RISC-V guest targets are **RV32, RV32E and RV64**. Nanos-lite schedules
threads on one emulated CPU. On x86-64 hosts, RV32 and RV64 can use the JIT.
NEMU also supports [IA-32 execution](guide/execution.md#ia-32-execution).
The threaded Navy runtime currently targets RISC-V.

## Quick start

The built-in RV64 test checks the emulator without a guest image or cross-compiler.
On Linux or WSL, install Git, GNU Make, GCC, G++, Flex, Bison and the development
packages for SDL2, readline and ncurses. Run these commands in Bash from the repository
root. The preset replaces `nemu/.config`. The first build fetches [Berkeley SoftFloat](nemu/tools/softfloat/README.md).

```bash
source scripts/setup-env.sh
make -C nemu riscv64-am-sdl_defconfig
SDL_VIDEODRIVER=dummy make -C nemu -j4 run
```

Look for **HIT GOOD TRAP**. The test writes a value to memory, reads it back and exits.

## Next steps

- **Run your own guest code.** Set up the [RISC-V toolchain](navy-apps/tests/toolchain-test/README.md) and [match the NEMU preset to the guest architecture](guide/execution.md#choose-a-build).
- **Boot an application.** Choose a [boot program and file system](nanos-lite/README.md#kernel-configuration). Back up guest data before running `update`, which [replaces the disk image and recreates selected directories](navy-apps/README.md#file-system-image).
- **Connect the guest to a network.** Configure [Ethernet in NEMU](guide/devices.md#ethernet-on-nemu) and [IPv4 sockets in Nanos-lite](nanos-lite/README.md#ipv4-networking) separately.

## Licence

This project uses [Mulan PSL v2](LICENSE). Third-party components retain their own licences,
including the [bitmap fonts](navy-apps/apps/NavyMusicPlayer/assets/OFL.txt)
and [FLAC decoder](navy-apps/apps/NavyMusicPlayer/assets/COPYING.Xiph).
