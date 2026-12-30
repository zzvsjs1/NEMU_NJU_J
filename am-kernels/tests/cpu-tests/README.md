# CPU tests

## Testing the AM klib allocator

Run from the repository root with NEMU configured for RV64 and the RISC-V
cross-toolchain on `PATH`. Each test boots as a separate guest. The normal
CPU test sweep also discovers these files under `tests/common`.

```bash
source scripts/setup-env.sh
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy NEMU_NET=off
NEMUFLAGS=-b make -C am-kernels/tests/cpu-tests ARCH=riscv64-nemu \
    ALL="malloc-safety malloc-reuse malloc-picolibc malloc-mimalloc" run
```

Check the four PASS/FAIL lines in the summary. The Makefile collects failures
and can still exit successfully. Use `ARCH=riscv32-nemu` with an RV32 emulator.
To check the allocator's boundary tags and free lists after each change,
prefix the make command with `CFLAGS=-DKLIB_HEAP_CHECK`. Leave assertions
enabled for that run. The normal native target uses the host libc.

- [malloc-safety](tests/common/malloc-safety.c) checks alignment, zero-size
  requests, overflow and large allocations on the platform heap.
- [malloc-reuse](tests/common/malloc-reuse.c) exercises coalescing, bin lookup,
  exhaustion, resizing and recovery on a small unaligned heap.
- [malloc-picolibc](tests/common/malloc-picolibc.c) checks extreme sizes,
  grows a single object in 128 steps and shuffles 128 live allocations over
  ten rounds. It checks preserved bytes before refilling each resized block.
  A near-capacity allocation after each round checks recovery of the 512 KiB
  guest heap in place of upstream allocator statistics.
- [malloc-mimalloc](tests/common/malloc-mimalloc.c) interleaves short-lived
  and retained objects, grows the object table and carries objects across
  four rounds. It checks each word at allocation and release. The single
  worker exchanges objects with a persistent buffer without threads or
  atomics. This exercises lifetimes only and does not test thread safety.

Both ports use fixed seeds, the AM test harness and klib's standard C
allocation interfaces. No upstream library or network access is required
to run them. They omit allocator-specific APIs, checks of freed storage,
`errno` and assumptions about the contents of newly grown memory.

## Upstream sources and redistribution

| Port | Pinned sources | Licence |
| --- | --- | --- |
| Picolibc 1.8.10 | [malloc.c](https://github.com/picolibc/picolibc/blob/51a8b32857e75345c37652a80b5cda98b28d69e5/test/malloc.c) and [malloc_stress.c](https://github.com/picolibc/picolibc/blob/51a8b32857e75345c37652a80b5cda98b28d69e5/test/malloc_stress.c) | BSD-3-Clause, Keith Packard |
| mimalloc v2.2.4 | [test-stress.c](https://github.com/microsoft/mimalloc/blob/fbd8b99c2b828428947d70fdc046bb55609be93e/test/test-stress.c) and [LICENSE](https://github.com/microsoft/mimalloc/blob/fbd8b99c2b828428947d70fdc046bb55609be93e/LICENSE) | MIT, Microsoft and Daan Leijen |

The two test ports retain their respective notices and full licence texts
in the source headers. Keep these notices with redistributed sources.
When distributing test binaries, include the corresponding notices, terms
and disclaimers in the accompanying material. These tests are separate
guest programs and add no third-party code to klib.
