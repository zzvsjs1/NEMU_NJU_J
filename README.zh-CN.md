# NEMU 全系统模拟器

[English](README.md) · 简体中文

本项目基于[南京大学的 NEMU](https://github.com/NJU-ProjectN/nemu)。
仓库包含模拟器、内核和 Navy 应用，从单步调试指令到运行图形桌面都可以在这里完成。
[Nanos-lite 调度器和线程运行库](nanos-lite/THREADS.md)目前面向 RV32、RV32E+A 和 RV64，x86（IA-32）和 MIPS32 客户机移植留待后续完成。

- 在 x86-64 主机上运行 RV32 和 RV64 程序时，可启用即时编译（JIT）加速。
- 可以单步执行指令、查看寄存器和内存，或用 DiffTest 对比执行结果。
- 在 [NWM 桌面](nanos-lite/NWM.md)上用键盘和鼠标操作应用，播放音频，读写 FAT32 磁盘。

## 快速开始

在 Linux 或 WSL 下安装 Git、GNU Make、GCC、G++、Flex、Bison，以及 SDL2、readline 和 ncurses 的开发包。
在仓库根目录打开 Bash，运行以下命令。加载预设会覆盖 `nemu/.config`，首次编译会下载 Berkeley SoftFloat。

```bash
source scripts/setup-env.sh
make -C nemu riscv64-am-sdl_defconfig
SDL_VIDEODRIVER=dummy make -C nemu -j4 run
```

看到 **HIT GOOD TRAP** 就说明自测通过了。内置的 RV64 程序会向内存写入一个值，读回后退出。
这一步无需准备系统镜像或交叉编译器。

## 启动桌面

接下来需要能显示 SDL 窗口的图形环境、Python 3（`python` 和 `python3` 都应可用）
和 [RISC-V 交叉编译工具链](navy-apps/tests/toolchain-test/README.md)，默认前缀为 `riscv64-unknown-elf-`。
请使用 GCC 16.1.0。首次构建会从 GNU 下载 GCC 发布包，从 GitHub 拉取 Newlib 4.6.0。
部分应用依赖通过 SSH 拉取。

**请先备份客户机中的数据。** `update` 会替换磁盘镜像，并[重建 `navy-apps/fsimg/` 下的部分目录](navy-apps/README.md#文件系统镜像)。
在刚才的终端中运行以下命令。FCEUX 需要一个 ROM 目录，即使暂时没有游戏也要创建它。

```bash
mkdir -p fceux-am/nes/rom
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b update run
```

在启动器中选择 **Terminal**、**FCEUX** 或 [NavyMusicPlayer](navy-apps/apps/NavyMusicPlayer/README.zh-CN.md)。
按 **Alt+R** 可重新打开启动器。下次沿用已有镜像时，去掉命令中的 `update` 即可。

要保存常用选项，运行 `make -C nanos-lite menuconfig`。在菜单中选择 **RV64**、**NWM desktop** 和 **FAT32**，之后可直接用 `make -C nanos-lite run` 启动已有镜像。
用 `make -C nanos-lite showconfig` 查看生效的设置。[Nanos-lite 内核配置](nanos-lite/README.md#kernel-configuration)与 NEMU 独立，内核的 lwIP 和模拟器的网卡后端分别启用。

## 文档

| 指南 | 内容 |
| --- | --- |
| [CPU 和 JIT](guide/execution.zh-CN.md) | 指令集、浮点运算、异常处理与 JIT 配置 |
| [调度与线程](nanos-lite/THREADS.md) | 前后台 CPU 份额、pthread、线程局部存储与单进程检查 |
| [设备](guide/devices.zh-CN.md) | 显示、输入、时钟、音频、磁盘和以太网 |
| [Navy 应用](navy-apps/README.md#中文) | 编译应用、在 Linux 上运行、安装到客户机 |
| [窗口管理器](navy-apps/apps/nwm/README.md) | 快捷键与应用通信协议 |
| [基准测试](guide/benchmarks.md) | 如何复测和解读已有的性能数据 |

## 许可

NEMU 采用[木兰宽松许可证第 2 版](LICENSE)。第三方组件各自保留原有许可，
包括播放器的[点阵字体](navy-apps/apps/NavyMusicPlayer/assets/OFL.txt)和 [FLAC 解码器](navy-apps/apps/NavyMusicPlayer/assets/COPYING.Xiph)。
