# NEMU

NEMU executes guest programs and emulates the CPU, memory, interrupts and
devices they use. The [repository overview](../README.md) describes how
AbstractMachine, Nanos-lite and Navy run on the emulator.

## Execution and debugging

Use the interpreter for single-stepping, register and memory inspection,
watchpoints and instruction tracing. The monitor also supports snapshots,
expression evaluation without symbols and differential testing against a
reference implementation such as QEMU.

On x86-64 hosts the JIT translates blocks of RV32, RV64 or IA-32 instructions
into native code. See [CPU execution and JIT settings](../guide/execution.md)
for build presets, runtime options and instruction coverage.

| Guest | Execution and architectural limits |
| --- | --- |
| RV32 | RV32IMA with Sv32 paging. Optional scalar F and D extensions. D requires F. |
| RV32E | RV32EMA with 16 integer registers. The AM and Nanos-lite targets use the interpreter. |
| RV64 | RV64IMA with Sv39 paging. The optional floating-point configuration enables F and D together. |
| IA-32 | The interpreter handles instructions outside the [JIT subset](../guide/execution.md#ia-32-execution). Real mode and x87 are unsupported. |
| MIPS32 | Address translation requires a TLB. CP1 floating-point instructions are unsupported. |

## RISC-V implementation

The interpreter and JIT share the [Berkeley SoftFloat implementation](src/softfloat/README.nemu.md)
for scalar F/D version 2.2. All seven configured floating-point opcode groups
use the shared executor. On RV64, a successful arithmetic operation can continue
in the same JIT block. Floating-point loads and stores use the memory helpers
and end the block so the emulator can handle faults, device access, page table
changes and code invalidation.

The [memory management unit](../guide/execution.md#translation-and-invalidation)
checks address translations and page permissions. The
[trap handling guide](../guide/execution.md#risc-v-instructions-and-exceptions)
describes exception delivery, interrupts and the remaining privilege limitations.

## Devices and verification

NEMU supports port-mapped and memory-mapped I/O. The [device guide](../guide/devices.md)
covers serial I/O, timers, keyboard and mouse input, graphics, audio, disks,
SD cards and Ethernet.

- [Build and run the RV64 self-test](../README.md#quick-start)
- [Run the CPU and JIT checks](../guide/execution.md#checks-and-cleanup)
- [Reproduce the JIT benchmarks](../guide/benchmarks.md)
- [Run the device checks](../guide/devices.md#checks)
