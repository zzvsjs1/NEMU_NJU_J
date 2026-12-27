# JIT benchmarks · JIT 基准测试

[Project](../README.md) · [项目首页](../README.zh-CN.md) · [JIT settings](execution.md) · [JIT 配置](execution.zh-CN.md)

The tables record earlier measurements. Run the checks again when
comparing machines or revisions. The workloads measure integer execution and
do not isolate floating-point performance.

下表保留了历史测量数据。比较不同机器或代码版本时，请重新测量。
这些测试以整数运算为主，无法单独反映浮点性能。

## Run the checks · 运行检查

Run from the repository root in Bash with the RISC-V toolchain installed.
The presets replace `nemu/.config`. The RV32 script checks the JITBench ALU time
and MicroBench score. The RV64 script compares BranchMark checksums and checks
how many guest instructions run per JIT entry with counters enabled.

安装 RISC-V 工具链后，在仓库根目录的 Bash 中执行。加载预设会覆盖 `nemu/.config`。
RV32 脚本检查 JITBench 的算术逻辑运算耗时和 MicroBench 得分。
RV64 脚本核对 BranchMark 的校验值，并在开启计数器时检查每次进入 JIT 平均执行的客户机指令数。

```bash
source scripts/setup-env.sh
make -C nemu riscv32-am-headless-jit_defconfig
make -C nemu -j4
bash scripts/check-rv32-jit-performance.sh
bash scripts/check-rv64-jit-performance.sh
```

## Collect samples · 采样

The commands below show one pass. For each configuration, build once, run each
benchmark once to warm up, then repeat its command five times before switching configurations.
Keep the host and workload fixed. Use the median and the full range. Only count
runs that pass validation. In the recorded runs JITBench returned `0x5d10403f`
and BranchMark returned `0x67c146ec`.

下方命令展示一轮测试。每种配置先编译一次，每项测试预热一次，再重复该测试命令五次，然后切换配置。
只记录通过校验的数据，取中位数并保留最小值和最大值。
对比时使用相同主机和相同负载。原记录中，JITBench 的校验值为 `0x5d10403f`，BranchMark 为 `0x67c146ec`。

```bash
(
  set -e
  source scripts/setup-env.sh
  export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
  unset NEMU_DISABLE_JIT NEMU_JIT_STATS

  make -C nemu riscv32-am-headless-jit_defconfig
  make -C nemu -j4
  make -C am-kernels/benchmarks/microbench ARCH=riscv32-nemu mainargs=ref run
  make -C am-kernels/benchmarks/jitbench ARCH=riscv32-nemu run
  NEMU_DISABLE_JIT=1 make -C am-kernels/benchmarks/microbench ARCH=riscv32-nemu mainargs=ref run
  NEMU_DISABLE_JIT=1 make -C am-kernels/benchmarks/jitbench ARCH=riscv32-nemu run

  make -C nemu riscv64-am-headless_defconfig
  make -C nemu -j4
  make -C am-kernels/benchmarks/branchmark ARCH=riscv64-nemu run

  make -C nemu riscv64-am-headless-jit_defconfig
  make -C nemu -j4
  make -C am-kernels/benchmarks/branchmark ARCH=riscv64-nemu run
)
```

## Recorded results · 测量记录

| Scope | Benchmark | Mode | Median result | Observed min-max |
|-------|-----------|------|---------------|------------------|
| RV32 | MicroBench | JIT enabled | `21358 Marks`, `2,202,897,617 instr/s` | `19426-21945 Marks`, `2,014,072,761-2,236,660,654 instr/s` |
| RV32 | MicroBench | same build, `NEMU_DISABLE_JIT=1` | `1383 Marks`, `117,205,313 instr/s` | `1371-1396 Marks`, `115,743,322-117,939,968 instr/s` |
| RV32 | JITBench | JIT enabled | `ALU 7.698 ms`, `Memory 3.657 ms`, `4,342,105,601 instr/s` | `ALU 7.422-8.019 ms`, `Memory 3.610-3.959 ms`, `3,870,430,315-4,588,149,835 instr/s` |
| RV32 | JITBench | same build, `NEMU_DISABLE_JIT=1` | `ALU 412.333 ms`, `Memory 182.690 ms`, `119,325,465 instr/s` | `ALU 403.590-422.094 ms`, `Memory 177.990-191.186 ms`, `116,053,164-122,062,239 instr/s` |
| RV64 | BranchMark | direct interpreter, no JIT counters | `guest_us=118747`, `checksum=0x67c146ec` | `guest_us=114080-120964` |
| RV64 | BranchMark | JIT enabled, no JIT counters | `guest_us=1083`, `checksum=0x67c146ec`, `speedup=109.65x` | `guest_us=1036-1131` |

RV32 used one binary with statistics compiled in. With `NEMU_DISABLE_JIT=1` it could
still use the fast executor. The RV64 timings compare separate builds without counters.
Five additional RV64 runs with counters each reported `avg_jit_entry_insns=20413.95`.

RV32 的两组数据来自同一份带计数器的程序。关闭 JIT 后仍可能使用快速执行器。
RV64 分别测量了解释器和 JIT，两组计时都关闭了计数器。
另做的五次带计数器测试中，每次均得到 `avg_jit_entry_insns=20413.95`。

| Metric / 指标 | Speed-up / 加速比 |
| --- | --- |
| Elapsed time / 耗时 | `118747 µs / 1083 µs ≈ 109.65×` |
| Throughput score / 吞吐量得分 | `21358 / 1383 ≈ 15.44×` |

## Earlier comparisons · 更早的对比数据

| Scope | Benchmark | Mode | Result |
|-------|-----------|------|--------|
| Previous RV32 sample | MicroBench | JIT enabled | `25374 Marks`, `2,615,873,637 instr/s` |
| Previous RV32 sample | MicroBench | `NEMU_DISABLE_JIT=1` | `1531 Marks`, `130,571,528 instr/s` |
| Previous RV32 sample | JITBench | JIT enabled | `ALU 7.052 ms`, `Memory 3.559 ms` |
| Previous RV32 sample | JITBench | `NEMU_DISABLE_JIT=1` | `ALU 367.962 ms`, `Memory 164.339 ms` |
| Previous RV64 sample | BranchMark | interpreter | `guest_us=99327`, `checksum=0x67c146ec` |
| Previous RV64 sample | BranchMark | statistics-enabled JIT | `guest_us=1037`, `avg_jit_entry_insns=20413.95`, `speedup=95.78x` |
| Previous x86 sample | MicroBench | JIT enabled | `18246 Marks`, `2,123,334,697 instr/s` |
| Previous x86 sample | MicroBench | `NEMU_DISABLE_JIT=1` | `336 Marks`, `31,123,524 instr/s` |
| RV32 JIT reference | MicroBench | JIT enabled | `27098 Marks`, `2,860,733,499 instr/s` |
| RV32 JIT reference | JITBench | JIT enabled | `ALU 8.436 ms`, `Memory 3.528 ms`, `4,049,658,568 instr/s` |
| RV32 JIT reference | MicroBench | `NEMU_DISABLE_JIT=1` | `3322 Marks`, `275,864,060 instr/s` |
| RV32 JIT reference | JITBench | `NEMU_DISABLE_JIT=1` | `ALU 157.041 ms`, `Memory 77.442 ms`, `302,722,837 instr/s` |
| RV32 non-strict export | MicroBench | JIT enabled | `25041 Marks`, `2,480,000,000 instr/s` |
| RV32 non-strict export | JITBench | JIT enabled | `ALU 7.304 ms`, `Memory 4.352 ms`, `4,520,000,000 instr/s` |
| RV32 non-JIT reference | MicroBench | non-JIT | `3141 Marks`, `271,000,633 instr/s` |
| RV32 baseline reference | MicroBench | interpreter | `694 Marks`, `58,319,798 instr/s` |
| RV32/RV64 interpreter reference | CoreMark | RV32 pure interpreter | `586 Marks`, `4980 ms`, `62,912,314 instr/s` |
| RV32/RV64 interpreter reference | CoreMark | RV64 direct interpreter | `1259 Marks`, `2319 ms`, `154,708,727 instr/s` |

Both CoreMark samples ran for less than ten seconds and are for local comparison only.
两次 CoreMark 测量都不足十秒，仅供本地对比，不能作为正式成绩。

For historical comparisons, `legacy/baseline-master` predates the disk and JIT work,
`legacy/onscripter-disk` contains the ONScripter disk changes and `performance_improve`
is the earlier non-JIT baseline.

需要复查旧版本时，`legacy/baseline-master` 对应加入磁盘和 JIT 之前的版本，
`legacy/onscripter-disk` 保留 ONScripter 磁盘支持，`performance_improve` 是早期未引入 JIT 的优化版本。
