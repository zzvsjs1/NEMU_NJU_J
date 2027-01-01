# NEMU 全系统模拟器

[English](README.md) · 简体中文

本项目基于[南京大学的 NEMU](https://github.com/NJU-ProjectN/nemu)，提供全系统模拟环境，用于运行和调试 RISC-V 软件并分析其性能。
本仓库集成了模拟器、AbstractMachine（AM）、Nanos-lite 内核以及 Navy 运行库、应用和测试套件。

裸机程序直接使用 AM 提供的接口。
Navy 应用在用户态运行，通过系统调用请求 Nanos-lite 提供服务，内核再通过 AM 访问同一套模拟硬件。
调试文件读写、画面更新或网络收发时，可以从应用的系统调用一路跟踪到内核对设备寄存器的访问。

## 文档

| 组件 | 职责 | 相关文档 |
| --- | --- | --- |
| [NEMU](nemu/README.md) | 模拟 CPU、内存和外设。解释器支持监视点和 DiffTest。 | [CPU 与 JIT](guide/execution.zh-CN.md) · [设备](guide/devices.zh-CN.md) · [运行检查](guide/execution.zh-CN.md#检查与清理) |
| [AbstractMachine](abstract-machine/) | 为客户机程序提供启动、异常处理、虚拟内存管理和设备访问接口。 | [构建目标与 ABI](guide/execution.zh-CN.md#选择构建配置) |
| [AM 内核与测试](am-kernels/) | 提供独立的裸机测试和基准程序，验证 CPU 执行和内存分配。 | [klib 分配器测试](am-kernels/tests/cpu-tests/README.md) · [MallocBench](am-kernels/benchmarks/mallocbench/README.md) · [JIT 基准测试](guide/benchmarks.md) |
| [Nanos-lite](nanos-lite/) | 加载 ELF 程序，管理地址空间，调度线程，提供文件和套接字操作。 | [内核配置](nanos-lite/README.md#kernel-configuration) · [进程与进程间通信](nanos-lite/IPC.md) · [调度与线程](nanos-lite/THREADS.md) |
| [Navy](navy-apps/) | 提供用户态运行库、应用和测试程序。应用也可以直接在 Linux 上运行。 | [应用与镜像](navy-apps/README.md#中文) · [C++23 运行库](navy-apps/runtime/cxx/README.md) · [POSIX 线程](navy-apps/libs/libos/src/pthread/README.md) |

RISC-V 客户机支持 **RV32、RV32E 和 RV64**。Nanos-lite 在一个模拟 CPU 上调度线程。
在 x86-64 主机上运行 RV32 和 RV64 程序时可以启用 JIT。NEMU 也支持 [IA-32 指令执行](guide/execution.zh-CN.md#ia-32-执行)。
Navy 的线程运行库目前面向 RISC-V。

## 快速开始

内置的 RV64 自测可以验证模拟器是否正常工作，无需准备客户机镜像或交叉编译器。
在 Linux 或 WSL 下安装 Git、GNU Make、GCC、G++、Flex、Bison，以及 SDL2、readline 和 ncurses 的开发包。
在仓库根目录打开 Bash，运行以下命令。加载预设会覆盖 `nemu/.config`，首次编译会下载 [Berkeley SoftFloat](nemu/tools/softfloat/README.md)。

```bash
source scripts/setup-env.sh
make -C nemu riscv64-am-sdl_defconfig
SDL_VIDEODRIVER=dummy make -C nemu -j4 run
```

自测程序向内存写入一个值，读回后退出。看到 **HIT GOOD TRAP** 就说明自测通过了。

## 下一步

- **运行自己的客户机程序。** 安装 [RISC-V 交叉编译工具链](navy-apps/tests/toolchain-test/README.md)，选择[与客户机架构匹配的 NEMU 预设](guide/execution.zh-CN.md#选择构建配置)。
- **启动应用。** 在[内核配置](nanos-lite/README.md#kernel-configuration)中选择启动程序和文件系统。执行 `update` 前请先备份客户机数据，该操作会[替换磁盘镜像并重建部分目录](navy-apps/README.md#文件系统镜像)。
- **配置客户机网络。** 分别配置 [NEMU 以太网设备](guide/devices.zh-CN.md#nemu-以太网)和 [Nanos-lite 的 IPv4 网络与套接字](nanos-lite/README.md#ipv4-networking)。

## 许可

本项目采用[木兰宽松许可证第 2 版](LICENSE)。第三方组件各自保留原有许可，
包括[点阵字体](navy-apps/apps/NavyMusicPlayer/assets/OFL.txt)和 [FLAC 解码器](navy-apps/apps/NavyMusicPlayer/assets/COPYING.Xiph)。
