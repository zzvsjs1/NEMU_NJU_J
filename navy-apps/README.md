# Navy Application Framework

English · [简体中文](#中文) · [Applications](apps) · [Libraries](libs) · [Tests](tests)

Navy builds applications for Nanos-lite and lets you run them directly on Linux.
Try [NavyMusicPlayer](apps/NavyMusicPlayer/README.md) for audio playback.
[NWM](apps/nwm/README.md) and [NTerm](apps/nterm/README.md) are no longer maintained.
Their source and protocol notes remain available for reference.

## Build instructions

Run these commands from the repository root in Bash. This example checks the
framebuffer on Linux without opening a window. It needs a C/C++ compiler, Make and SDL2.

```bash
source scripts/setup-env.sh
SDL_VIDEODRIVER=dummy make -C navy-apps/tests/framebuffer-test ISA=native run
```

`ISA=native` uses the host libraries and loads Navy's [device adapter](libs/libos/src/native.cpp)
through `LD_PRELOAD`. For a guest, match the application ISA to the kernel. For example,
`ISA=riscv64` goes with `ARCH=riscv64-nemu`. The [guest toolchain](tests/toolchain-test/README.md)
uses GCC 16.1.0 with the prefix `riscv64-unknown-elf-` for both RV32 and RV64.
The build fetches Newlib 4.6.0 and the GNU sources for libgcc automatically.

| Task | Command |
| --- | --- |
| Build the player | `make -C navy-apps/apps/NavyMusicPlayer ISA=riscv64 app` |
| Install it in `fsimg/bin/` | `make -C navy-apps/apps/NavyMusicPlayer ISA=riscv64 install` |
| Build one library | `make -C navy-apps/libs/libbdf ISA=riscv64 archive` |
| Remove the player build | `make -C navy-apps/apps/NavyMusicPlayer clean` |

Nanos programs on RV32, RV32E+A and RV64 use the
[pthread runtime](libs/libos/src/pthread/README.md) by default. A program
starts with one thread. Existing `NAVY_RUNTIME=legacy` and `pthread` builds
use the same C libraries. On each target, `cxx` and `cxx-pthread` select the
same [C++ sysroot](runtime/cxx/README.md). All use the
[Nanos-lite scheduler](../nanos-lite/THREADS.md). The x86 and MIPS32 guest
ports are future work.

On Nanos, `SDL_CreateMutex()` works before `SDL_Init()`. Each allocation
holds an [independent recursive lock](libs/libos/src/pthread/README.md#why-onscripter-creates-over-1280-mutexes)
and uses no pthread table slot. Before calling `SDL_DestroyMutex()`, release
every recursive level and make sure no other thread can use the mutex.

## File system image

Nanos-lite uses `NANOS_INIT` to select what to install and launch. For example,
`NANOS_INIT=NavyMusicPlayer` [starts the player directly](apps/NavyMusicPlayer/README.md#boot-the-player).

**Back up files before running `update`.** Navy recreates `bin/`, `share/games/`,
`share/slides/` and `tmp/` under `navy-apps/fsimg/` and replaces `navy-apps/build/ramdisk.img`.
It keeps `fsimg/share/music/`. Changes made only inside the old image are lost.

For a single boot target, set `NAVY_APPS` and `NAVY_TESTS` to choose which programs to install.
The [Navy Makefile](Makefile) also accepts `APPS` and `TESTS` directly.
`fsimg` installs files and `ramdisk` packs them. FAT32 is the default and supports
directories and UTF-8 names. `FS_MODE=flat` generates a file table in `build/ramdisk.h`
and requires exact file paths.

## Special files

Use [NDL](libs/libndl/include/NDL.h) or [miniSDL](libs/libminiSDL) for input, graphics and sound.
The [device guide](../guide/devices.md) covers event records, pixel offsets and `ioctl` calls.

| Device | Purpose |
| --- | --- |
| `/dev/keyboard`, `/dev/mouse` | Independent input queues. `NDL_PollEvent()` reads both. |
| `/dev/serial` | Console output |
| `/dev/framebuffer` | Display size, pixels and cursor |
| `/dev/audio` | Signed 16-bit PCM playback |
| `/dev/sc55` | MIDI synthesis on NEMU with the optional backend and ROMs |

For application development, see the [system calls](libs/libos/src/syscall.c)
and the [RISC-V C++ runtime](runtime/cxx/README.md).
[libscore](libs/libscore) reads MUS and MIDI for Doom and NavyMusicPlayer.
[libFLAC](libs/libflac/Makefile) downloads the Xiph 1.5.0 decoder on first use.

---

## 中文

浏览[应用](apps)、[运行库](libs)和[测试](tests)。

Navy 为 Nanos-lite 构建应用，也可以直接在 Linux 上运行应用。
你可以用 [NavyMusicPlayer](apps/NavyMusicPlayer/README.zh-CN.md) 播放音乐。
[NWM](apps/nwm/README.md) 和 [NTerm](apps/nterm/README.md) 已停止维护，保留源码和协议说明供查阅。

### 编译方法

准备好 C/C++ 编译器、Make 和 SDL2 开发包，在仓库根目录打开 Bash。
以下命令会在 Linux 上检查帧缓冲区，无需打开窗口。

```bash
source scripts/setup-env.sh
SDL_VIDEODRIVER=dummy make -C navy-apps/tests/framebuffer-test ISA=native run
```

`ISA=native` 使用主机的运行库，通过 `LD_PRELOAD` 加载 [Navy 设备适配层](libs/libos/src/native.cpp)。
为客户机编译时，应用与内核的指令集要匹配。例如，`ISA=riscv64` 对应 `ARCH=riscv64-nemu`。
RV32 和 RV64 都使用 [`riscv64-unknown-elf-` 工具链](tests/toolchain-test/README.md)中的 GCC 16.1.0。
构建时会自动获取 Newlib 4.6.0 和 GNU 官方的 libgcc 源码。

| 操作 | 命令 |
| --- | --- |
| 编译播放器 | `make -C navy-apps/apps/NavyMusicPlayer ISA=riscv64 app` |
| 安装到 `fsimg/bin/` | `make -C navy-apps/apps/NavyMusicPlayer ISA=riscv64 install` |
| 单独编译一个库 | `make -C navy-apps/libs/libbdf ISA=riscv64 archive` |
| 清理播放器的构建产物 | `make -C navy-apps/apps/NavyMusicPlayer clean` |

RV32、RV32E+A 和 RV64 的 Nanos 程序默认使用[线程运行库](libs/libos/src/pthread/README.md)。
程序启动时只有主线程。`NAVY_RUNTIME=legacy` 和 `pthread` 共用一套 C 库，
每个架构下的 `cxx` 和 `cxx-pthread` 共用一套 [C++ 运行库](runtime/cxx/README.md)。
这些配置共用 [Nanos-lite 调度器](../nanos-lite/THREADS.md)。x86 和 MIPS32 客户机支持留待后续实现。

为简化交叉编译和各 ABI 的维护，AM 和 Navy 暂不引入 `libatomic`。
RV32 和 RV32E 不提供 64 位原子操作，三个目标均不提供 16 字节原子操作所需的运行库辅助函数。
可运行 `bash tools/check-navy-cxx.sh all` 验证三个架构的 C++ 运行库和并发功能。

在 Nanos 上，应用可以在 `SDL_Init()` 之前调用 `SDL_CreateMutex()`。
每个对象内含一把[独立的递归锁](libs/libos/src/pthread/README.md#why-onscripter-creates-over-1280-mutexes)，
不占用 pthread 同步对象表的槽位。调用 `SDL_DestroyMutex()` 前，需逐次解锁至完全释放，并确保其他线程不再使用该锁。

### 文件系统镜像

Nanos-lite 根据 `NANOS_INIT` 选择要安装和启动的程序。例如，指定 `NANOS_INIT=NavyMusicPlayer` 可[直接打开播放器](apps/NavyMusicPlayer/README.zh-CN.md#启动播放器)。

**运行 `update` 前请先备份。** Navy 会重建 `navy-apps/fsimg/` 下的 `bin/`、`share/games/`、
`share/slides/` 和 `tmp/`，并替换 `navy-apps/build/ramdisk.img`。
`fsimg/share/music/` 会保留，只有旧镜像里才有的数据会丢失。

单程序启动时，可通过 `NAVY_APPS` 和 `NAVY_TESTS` 指定要安装的程序。
直接调用 [Navy Makefile](Makefile) 时，使用 `APPS` 和 `TESTS` 选择程序。
`fsimg` 负责安装，`ramdisk` 负责打包。默认的 FAT32 支持目录和 UTF-8 文件名。
`FS_MODE=flat` 会生成文件表 `build/ramdisk.h`，打开文件时需要完整路径。

### 特殊文件

应用可以通过 [NDL](libs/libndl/include/NDL.h) 或 [miniSDL](libs/libminiSDL) 处理输入、图形和声音。
事件格式、像素偏移量和 `ioctl` 调用详见[设备指南](../guide/devices.zh-CN.md)。

| 设备 | 用途 |
| --- | --- |
| `/dev/keyboard`、`/dev/mouse` | 键盘和鼠标各有独立队列，可用 `NDL_PollEvent()` 同时读取 |
| `/dev/serial` | 串口输出 |
| `/dev/framebuffer` | 查询屏幕尺寸、写入像素、设置鼠标指针 |
| `/dev/audio` | 播放 16 位有符号 PCM 音频 |
| `/dev/sc55` | 在 NEMU 上合成 MIDI，需要可选后端和 ROM |

开发应用时可查阅[系统调用](libs/libos/src/syscall.c)和 [RISC-V C++ 运行库](runtime/cxx/README.md)。
[libscore](libs/libscore) 为 Doom 和 NavyMusicPlayer 解析 MUS 和 MIDI。
[libFLAC](libs/libflac/Makefile) 在首次构建时下载 Xiph 1.5.0 解码器。
