# CPU execution and JIT settings

[Project](../README.md) · [简体中文](execution.zh-CN.md) · [Benchmarks](benchmarks.md)

Use the interpreter for single-stepping, tracing, watchpoints and DiffTest.
On x86-64 hosts, the JIT can translate blocks of RV32, RV64 or IA-32 instructions
to native code. Both paths return control to the CPU loop regularly to handle
devices and interrupts. Device timing is based on instruction counts.

## Choose a build

Run `source scripts/setup-env.sh` from the repository root in each Bash session.
It sets `AM_HOME`, `NEMU_HOME` and `NAVY_HOME`, with `ISA=riscv32` and `ARCH=riscv32-nemu`
as defaults. Use a matching NEMU configuration and guest architecture.

| NEMU preset | Guest `ARCH` | Purpose |
| --- | --- | --- |
| `riscv64-am-sdl_defconfig` | `riscv64-nemu` | Desktop with display and audio |
| `riscv64-am-headless_defconfig` | `riscv64-nemu` | Interpreter without a visible window |
| `riscv64-am-headless-jit_defconfig` | `riscv64-nemu` | JIT timing without counters |
| `riscv64-am-headless-jit-stats_defconfig` | `riscv64-nemu` | JIT diagnostics |
| `riscv32-am-headless-jit_defconfig` | `riscv32-nemu` | RV32 JIT with counters |
| `x86-am-jit_defconfig` | `x86-nemu` | IA-32 JIT with counters |

Loading a preset replaces `nemu/.config`. For example, to build the RV64 JIT and run CoreMark, use

```bash
source scripts/setup-env.sh
make -C nemu riscv64-am-headless-jit_defconfig
make -C nemu -j4
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy make -C am-kernels/benchmarks/coremark ARCH=riscv64-nemu run
```

Use `make -C nemu menuconfig` to change individual options. JIT options appear for
native ELF interpreter builds on supported x86-64 hosts with instruction, memory and
function tracing, watchpoints and DiffTest disabled. The RV64 executable keeps the name
`riscv64-nemu-interpreter`. Look for `jit: RISC-V64 native code arena` at startup.

NEMU uses the host compiler. AM and Navy use GNU17 and C++23, with `riscv64-unknown-elf-`
as the default RISC-V tool prefix. Set `CROSS_COMPILE` to use another compatible toolchain.
RV32 uses `rv32im_zicsr` with `ilp32`. RV64 uses `rv64im_zicsr_zifencei` with `lp64`.
See the [toolchain check](../navy-apps/tests/toolchain-test/README.md) and the optional
[RV64 C++ runtime](../navy-apps/runtime/cxx/README.md).

## Runtime options

Set variables before starting the emulator. Rebuild to change compile-time options.

| Variable | Effect |
| --- | --- |
| `NEMU_DISABLE_JIT=1` | Turn off the JIT for this run. RV32 may still use the fast executor. Select `CONFIG_RV32_ACCEL_NONE` to force the interpreter. |
| `NEMU_JIT_STATS=1` | Print counters if the matching `CONFIG_*_JIT_STATS` option was compiled in. |
| `NEMU_DISABLE_RV64_JIT_DIRECT_LINK=1` | Return to the dispatcher between RV64 blocks. |
| `NEMU_X86_JIT=0` | Disable only the IA-32 JIT. |
| `NEMU_X86_JIT_VERIFY_SOURCE=1` | Recheck source bytes for translated IA-32 blocks. |
| `NEMU_X86_JIT_HELPERS=0` | Limit IA-32 translation to operations that need no helpers. |
| `NEMU_X86_JIT_TRACE=1` | Compile frequently executed sequences of IA-32 blocks. |
| `NEMU_X86_JIT_BLOCK_LIMIT`, `NEMU_X86_JIT_TRACE_THRESHOLD` | Set the block length limit and trace threshold. |

The [IA-32 JIT](../nemu/src/isa/x86/jit.c) also has experimental switches for register
caching, paged access and native integer division. For example, `NEMU_X86_JIT_NATIVE_IDIV=1`
enables native `IDIV`. Leave these at their defaults when collecting a baseline.

## RISC-V instructions and exceptions

RV32 and RV64 share the [instruction decoder](../nemu/src/isa/riscv32/inst.c).
`nemu/src/isa/riscv64` is a symbolic link to `riscv32`. The decoder implements
RV32IM and RV64IM, including RV64 word operations, CSR access and optional scalar floating point.
Compressed, atomic, vector and hypervisor instructions are outside the implemented set.

On a trap, NEMU records the faulting PC, cause and trap value in `mepc`, `mcause`
and `mtval`. It updates `mstatus` and the privilege level, then jumps through `mtvec`.
AM saves a `Context`, calls the handler and returns through `mret`. For a system call,
`mcause` identifies the trap and `a7` holds the call number.

- A misaligned load traps before writing the destination register. A misaligned store
  traps before changing memory. The JIT must check these conditions before committing results.
- `fence` and `fence.i` retire as no-ops in the single-threaded interpreter. `wfi` has no
  timing effect. `sfence.vma` checks privilege and flushes the JIT data TLB where applicable.
- The private `nemu_trap` instruction signals test completion. `ebreak` raises a breakpoint.
- Ordinary traps enter machine mode. Supervisor trap delegation, full CSR write constraints
  and guest-visible `mie` and `mip` are incomplete or absent. Timer delivery uses an internal
  pending flag and `mstatus.MIE`.

### Floating point

The [RISC-V configuration](../nemu/src/isa/riscv32/Kconfig) selects the floating-point registers
and extensions. The first floating-point build fetches Berkeley SoftFloat Release 3e.
Run `make -C nemu/tools/softfloat prepare` to fetch and verify it in advance.

| Configuration | Integer / FP register widths | Extensions |
| --- | --- | --- |
| `CONFIG_RV32_FPU=y` | 32 / 32 bits | F |
| `CONFIG_RV32_FPU=y` and `CONFIG_RV32_D=y` | 32 / 64 bits | F and D |
| `CONFIG_RV64_FPU=y` | 64 / 64 bits | F and D |

The interpreter and JIT use the same SoftFloat implementation for rounding, exception flags,
NaNs and fused operations. The guest must enable floating-point state in `mstatus.FS`.
Floating-point loads and stores end a JIT block after the memory helper completes.
The standard AM and Nanos-lite builds keep their soft-float calling convention.

RV32D stores single-precision values in 64-bit registers using NaN-boxing. It rejects
conversions and moves that require 64-bit integer registers. Aligned `FLD` and `FSD`
use two 32-bit transfers, so they do not provide an atomic 64-bit memory operation.

### Translation and invalidation

The [MMU](../nemu/src/isa/riscv32/system/mmu.c) implements separate page walks.
RV32 Sv32 supports ordinary 4 KiB pages with limited permission checks. Invalid page-table
entries and unsupported superpages can stop NEMU with an assertion. Avoid using this path
to test full supervisor-mode or page-fault behaviour.

RV64 Sv39 checks the effective privilege, address, page permissions and accessed/dirty bits.
The JIT validates cached translations against the address space and access type.
MMIO, cross-page accesses and translation misses return to the memory helpers.
Stores and disk DMA that overwrite translated instructions invalidate affected blocks.
Direct links also check the destination PC, address space, privilege and fetch generation.

## IA-32 execution

The [IA-32 interpreter](../nemu/src/isa/x86/inst.c) handles instructions outside the JIT's
supported subset. The JIT records source pages, calls helpers for complex operations and
can link frequently used blocks. Its cache for ordinary 4 KiB non-PAE pages falls back
on a miss, a cross-page access, a device access or an uncertain permission check.

Generated code does not cover IA-32e, PAE, NX, x87, SSE, MMX, string instructions,
non-flat segmentation or full exception delivery.

## Checks and cleanup

Run checks from the repository root with the relevant toolchain installed.

```bash
bash scripts/check-riscv-difftest-state.sh
bash scripts/check-rv64-jit-correctness.sh
bash scripts/check-rv64-jit-io.sh
bash scripts/check-rv64-jit-store-invalidation.sh
bash scripts/check-x86-jit-smoke.sh
bash scripts/check-x86-jit-paged-memory-fastpath.sh
```

[`scripts/clean-build.sh`](../scripts/clean-build.sh) removes generated guest builds and
keeps NEMU configuration and Navy shared data. Add `--nemu` to clean the emulator build too.
