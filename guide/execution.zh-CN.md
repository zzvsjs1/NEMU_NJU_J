# CPU 执行与 JIT 配置

[项目首页](../README.zh-CN.md) · [English](execution.md) · [基准测试](benchmarks.md)

需要单步执行、跟踪指令、设置监视点或使用 DiffTest 时，请选择解释器。
在 x86-64 主机上，还可以用即时编译器（JIT）将一段 RV32、RV64 或 IA-32 指令翻译成主机指令。
两种执行方式都会定期回到 CPU 主循环，检查设备和中断。宿主虚拟计时器只设置待处理标志，
中断等到执行边界再投递，因此多个时钟节拍可能合并。

## 选择构建配置

每次打开 Bash 后，在仓库根目录运行 `source scripts/setup-env.sh`。
脚本会设置 `AM_HOME`、`NEMU_HOME` 和 `NAVY_HOME`，默认选择 `ISA=riscv32` 和 `ARCH=riscv32-nemu`。
构建客户机时，注意让 `ARCH` 与模拟器配置匹配。

| NEMU 预设 | 客户机 `ARCH` | 用途 |
| --- | --- | --- |
| `riscv64-am-sdl_defconfig` | `riscv64-nemu` | 启用显示和音频，运行桌面 |
| `riscv64-am-headless_defconfig` | `riscv64-nemu` | 无窗口的解释器 |
| `riscv64-am-headless-jit_defconfig` | `riscv64-nemu` | 测量 JIT 性能，关闭统计计数器 |
| `riscv64-am-headless-jit-stats_defconfig` | `riscv64-nemu` | 收集 JIT 诊断数据 |
| `riscv32-am-headless-jit_defconfig` | `riscv32-nemu` | 带统计计数器的 RV32 JIT |
| `riscv32e-am-headless_defconfig` | `riscv32e-nemu` | 裸机 RV32E 解释器，关闭 A 扩展 |
| `riscv32e-nanos-headless_defconfig` | `riscv32e-nemu` | Nanos-lite 的 RV32E 解释器，开启 A 扩展 |
| `x86-am-jit_defconfig` | `x86-nemu` | 带统计计数器的 IA-32 JIT |

加载预设会覆盖 `nemu/.config`。下面的命令构建 RV64 JIT 并运行 CoreMark。

```bash
source scripts/setup-env.sh
make -C nemu riscv64-am-headless-jit_defconfig
make -C nemu -j4
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy make -C am-kernels/benchmarks/coremark ARCH=riscv64-nemu run
```

用 `make -C nemu menuconfig` 调整单项配置。JIT 需要受支持的 x86-64 主机和原生 ELF 解释器构建。
关闭指令、内存和函数跟踪、监视点及 DiffTest 后，菜单才会显示 JIT 选项。
开启 JIT 后，RV64 可执行文件仍叫 `riscv64-nemu-interpreter`。
启动日志出现 `jit: RISC-V64 native code arena` 表示已启用 JIT。

NEMU 使用主机编译器。AM 和 Navy 使用 GNU17 和 C++23，RISC-V 工具链前缀默认为 `riscv64-unknown-elf-`。
可通过 `CROSS_COMPILE` 指定其他兼容工具链。
独立 AM 裸机程序和运行在 Nanos-lite 上的 Navy 应用分别使用下列默认参数。

| 目标 | 独立 AM 裸机程序 | Navy 应用 | ABI |
| --- | --- | --- | --- |
| RV32 | `rv32im_zicsr` | `rv32ima_zicsr` | `ilp32` |
| RV32E | `rv32em_zicsr` | `rv32ema_zicsr` | `ilp32e` |
| RV64 | `rv64im_zicsr_zifencei` | `rv64ima_zicsr_zifencei` | `lp64` |

Nanos-lite 在构建 RV32E 的 AM 时设置 `RV32E_A=1`。
[线程运行库](../nanos-lite/THREADS.md)对 IA-32 和 MIPS32 客户机的支持留待后续。
参见[工具链检查](../navy-apps/tests/toolchain-test/README.md)和可选的 [RV64 C++ 运行库](../navy-apps/runtime/cxx/README.md)。

## 运行时选项

在启动模拟器前设置环境变量。修改编译选项后需要重新构建。

| 环境变量 | 作用 |
| --- | --- |
| `NEMU_DISABLE_JIT=1` | 本次运行关闭 JIT。RV32 仍可能使用快速执行器，若只想运行解释器，构建时选择 `CONFIG_RV32_ACCEL_NONE`。 |
| `NEMU_JIT_STATS=1` | 输出统计信息，构建时须启用对应的 `CONFIG_*_JIT_STATS` 选项。 |
| `NEMU_ATOMIC_STATS=1` | 输出宿主原生原子操作、串行回退及 SC 成功和失败计数。 |
| `NEMU_SCHED_HZ` | 可选 60、125 或 250 Hz。独立 NEMU 默认 60 Hz，Nanos-lite 默认请求 250 Hz。 |
| `NEMU_DISABLE_RV64_JIT_DIRECT_LINK=1` | RV64 每执行完一个翻译块就返回调度器。 |
| `NEMU_X86_JIT=0` | 只关闭 IA-32 JIT。 |
| `NEMU_X86_JIT_VERIFY_SOURCE=1` | 重新核对 IA-32 翻译块的原始指令字节。 |
| `NEMU_X86_JIT_HELPERS=0` | 只翻译无需调用辅助函数的 IA-32 操作。 |
| `NEMU_X86_JIT_TRACE=1` | 编译频繁执行的 IA-32 指令块序列。 |
| `NEMU_X86_JIT_BLOCK_LIMIT`、`NEMU_X86_JIT_TRACE_THRESHOLD` | 设置翻译块的长度上限和热点判定阈值。 |

[IA-32 JIT](../nemu/src/isa/x86/jit.c) 还有寄存器缓存、分页访问和整数除法的实验选项。
例如，`NEMU_X86_JIT_NATIVE_IDIV=1` 会使用主机的 `IDIV` 指令。测量基准数据时，建议保留默认值。

## RISC-V 指令与异常

RV32 和 RV64 共用[指令解码器](../nemu/src/isa/riscv32/inst.c)。
`nemu/src/isa/riscv64` 是指向 `riscv32` 的符号链接。
解码器支持 RV32IMA、RV64IMA、RV64 字操作、CSR 访问和可选的标量浮点扩展。
RV32E 有 16 个整数寄存器，通过 `CONFIG_RV32E_A` 选择是否支持 A 扩展。
目前不支持压缩、向量和虚拟化扩展指令。

A 扩展支持字宽的 LR/SC 和 AMO，RV64 还支持双字形式。两种 RISC-V JIT 都把原子指令交给
[统一实现](../nemu/src/memory/atomic.c)，预约解除后继续运行翻译块。
在 x86-64 宿主上，对齐的 RAM 操作使用宿主原子指令。NEMU 负责处理陷入和重叠写入引起的预约失效，
写回相同数值也会使预约失效。

发生异常时，NEMU 把指令地址、异常原因和相关信息分别写入 `mepc`、`mcause` 和 `mtval`，
更新 `mstatus` 和特权级，再跳转到 `mtvec` 指定的入口。
AM 保存 `Context`，调用处理函数，最后通过 `mret` 返回。
系统调用发生时，`mcause` 表示陷入原因。RV32 和 RV64 将系统调用号放在 `a7`，RV32E 使用 `a5`。

- 读取未对齐地址时，必须在写入目标寄存器前触发异常。写入未对齐地址时，必须在修改内存前触发异常。
  JIT 也需要在提交结果前完成这些检查。
- 解释器为 `fence` 执行宿主内存屏障。`fence.i` 在解释器中无需额外操作，`wfi` 不会暂停计时。
  `sfence.vma` 检查特权级，并在启用 JIT 时刷新数据地址转换缓存。
- 私有指令 `nemu_trap` 用于通知模拟器测试结束。`ebreak` 触发断点异常。
- 普通异常进入机器模式。目前没有完整实现向监管模式委托异常、全部 CSR 写入约束以及客户机可见的 `mie` 和 `mip`。
  定时器中断使用内部待处理中断标志和 `mstatus.MIE`。

### 浮点运算

[RISC-V 配置](../nemu/src/isa/riscv32/Kconfig)决定启用哪些浮点扩展和寄存器。
首次启用浮点运算时会下载 Berkeley SoftFloat 3e，也可以提前运行 `make -C nemu/tools/softfloat prepare` 下载并校验。

| 配置 | 整数 / 浮点寄存器宽度 | 扩展 |
| --- | --- | --- |
| `CONFIG_RV32_FPU=y` | 32 / 32 位 | F |
| `CONFIG_RV32_FPU=y` 和 `CONFIG_RV32_D=y` | 32 / 64 位 | F 和 D |
| `CONFIG_RV64_FPU=y` | 64 / 64 位 | F 和 D |

解释器和 JIT 共用 SoftFloat 处理舍入、异常标志、NaN 和融合运算。
客户机需要通过 `mstatus.FS` 启用浮点状态。执行浮点访存指令时，JIT 在辅助函数完成后结束当前翻译块。
AM 和 Nanos-lite 默认仍采用软浮点调用约定。

RV32D 将单精度数据放在 64 位寄存器中，高 32 位全部置 1（NaN 装箱）。
需要 64 位整数寄存器的转换和搬移指令不可用。对齐的 `FLD` 和 `FSD` 分两次传输 32 位数据，
不能保证整个 64 位操作的原子性。

### 地址转换和缓存失效

[内存管理单元](../nemu/src/isa/riscv32/system/mmu.c)分别处理两种页表。
RV32 的 Sv32 支持 4 KiB 页。普通访存检查读、写或执行权限，原子操作还按访问类型检查特权级、
访问位和脏位。无效页表项和不支持的超级页触发页故障。物理页表不可访问时触发访问故障。
在 RAM 外取指会产生访问故障，且不会读取设备寄存器。

RV64 的 Sv39 检查有效特权级、地址、页面权限、访问位和脏位。
JIT 会根据地址空间和访问类型校验缓存项。访问设备寄存器、跨页访问或缓存未命中时，会转交给内存辅助函数。
如果写内存或磁盘 DMA 覆盖了已翻译的指令，相关翻译块会失效。
翻译块之间直接跳转前还要核对目标地址、地址空间、特权级和取指缓存的版本。

## IA-32 执行

[IA-32 解释器](../nemu/src/isa/x86/inst.c)负责处理 JIT 没有覆盖的指令。
JIT 记录原始指令所在的页面，复杂操作交给辅助函数，还可以直接连接频繁执行的指令块。
对于未启用 PAE 的普通 4 KiB 分页，遇到缓存未命中、跨页、设备访问或无法确认权限的情况时，回到常规访存流程。

JIT 生成的代码不覆盖 IA-32e、PAE、NX、x87、SSE、MMX、字符串指令、非平坦分段和完整的异常处理。

## 检查与清理

安装对应工具链后，在仓库根目录运行检查。

```bash
bash tools/check-nemu-atomics.sh all
bash scripts/check-riscv-difftest-state.sh
bash scripts/check-rv32-jit-correctness.sh
bash scripts/check-rv64-jit-correctness.sh
bash scripts/check-rv64-jit-io.sh
bash scripts/check-rv64-jit-store-invalidation.sh
bash scripts/check-x86-jit-smoke.sh
bash scripts/check-x86-jit-paged-memory-fastpath.sh
```

[`scripts/clean-build.sh`](../scripts/clean-build.sh) 清理客户机构建产物，保留 NEMU 配置和 Navy 共享数据。
加上 `--nemu` 还会清理模拟器的构建产物。
