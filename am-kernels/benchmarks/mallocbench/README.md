# MallocBench

Run both RISC-V guests from the repository root with the
[guest toolchain](../../../navy-apps/tests/toolchain-test/README.md) on `PATH`
and the usual NEMU build dependencies plus rsync installed.

```bash
bash tools/run-mallocbench.sh
```

The runner builds both headless NEMU JIT presets in a temporary workspace,
disables JIT counters for both, and leaves the active NEMU configuration
alone. It checks the exit traps and compares trace hashes, operation counts,
allocation counts and peak live payloads. Set `KEEP_TEST_ARTIFACTS=1` to
inspect the build logs and guest images.

## Workloads

The C port adapts the size classes and six-stage 80/20 access model from
[OLogN alloc-test](https://github.com/node-dot-cpp/alloc-test), pinned to
[allocator_tester.h in mimalloc-bench](https://github.com/daanx/mimalloc-bench/blob/897d04bb3e384c105e97216b298b0ba0e4a64c9e/bench/alloc-test/allocator_tester.h).
Its [BSD-3-Clause notice](https://github.com/daanx/mimalloc-bench/blob/897d04bb3e384c105e97216b298b0ba0e4a64c9e/bench/alloc-test/README.md)
is retained in [mallocbench.c](mallocbench.c). Preserve the notice, terms
and disclaimer in source distributions and accompanying materials for
binary distributions.

One worker toggles slots between allocated and free. It starts with roughly
half the 15,625 slots occupied. A 32-bit xorshift generator seeded with 41
prepares all requests before timing. The driver uses a 512 KiB klib arena,
with trace storage and slot tables outside it. A failed allocation, invalid
trace or failure to coalesce the heap after a run stops the benchmark.

| Trace | Slot selection | Requested size | Hash |
| --- | --- | --- | --- |
| fixed24 | Uniform | 24 bytes | `0ac333c8` |
| uniform | Uniform, same slots as fixed24 | 5–1,024 bytes, biased towards small sizes | `e5c0e999` |
| pareto | Seven bands of decreasing access frequency | Same size generator as uniform | `a337d8a0` |

The two uniform traces are local controls. The Pareto trace uses exact
integer band weights over 5⁶ slots. The hottest slot receives about 26%
of accesses. The generator, reduced scale, single worker and timing
protocol differ from upstream, so compare results within this port.

## Metrics

- **Throughput** uses the median NEMU emulation-thread CPU time for 524,288
  calls after one warm-up, measured five times with `AM_TIMER_CPUTIME`.
  `alloc_s` counts successful malloc calls per second over the mixed trace.
  `ops_s` counts both malloc and free. Timing includes trace dispatch, slot
  updates and checking for allocation failure. It excludes setup, random
  generation, payload access, teardown, printing and memory profiling.
- **Peak utilisation** is the largest sum of live requested bytes divided
  by the largest heap span reached during setup and replay. Span runs from
  the arena start to the farthest allocated block end, including headers,
  padding and intervening holes. The unused tail beyond that point is
  excluded. The two maxima need not occur together.
- **External fragmentation** is `1 - largest_free / free_bytes`. Both
  quantities count usable payload bytes in free blocks across the entire
  arena, including the free tail. This makes results sensitive to arena
  size. `frag_at_peak` is measured at the first peak live payload.
  `frag_mean` and `frag_max` summarise 128 observations taken every 4,096
  timed-trace operations in a separate, untimed replay. Shorter spikes
  between samples may be missed.

## Reference comparison

The baseline is `2141bb0`. For each ISA, the baseline and compact allocator
ran on the same NEMU JIT build with counters disabled. Six pairs of runs
alternated which version ran first. Each throughput figure is the median
of six `alloc_s` results, each obtained from five timed replays. These rates
include emulator overhead and depend on the host.

| ISA | Trace | Baseline malloc/s | Compact malloc/s | Change | Peak utilisation, before → after | Mean fragmentation, before → after |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| RV64 | fixed24 | 17,678,072 | 19,883,137 | +12.47% | 50.00% → 75.00% | 5.42% → 2.02% |
| RV64 | uniform | 15,852,689 | 18,101,645 | +14.19% | 49.42% → 62.93% | 42.08% → 16.45% |
| RV64 | pareto | 16,322,588 | 18,553,498 | +13.67% | 50.43% → 64.76% | 17.39% → 6.93% |
| RV32 | fixed24 | 8,672,502 | 10,976,168 | +26.56% | 75.00% → 75.00% | 2.03% → 2.02% |
| RV32 | uniform | 8,107,197 | 10,351,474 | +27.68% | 60.54% → 62.93% | 26.16% → 16.45% |
| RV32 | pareto | 8,278,402 | 10,495,660 | +26.78% | 61.56% → 64.76% | 12.40% → 6.93% |

Both guests now have the same block layout and produced identical memory
measurements on all three traces.

| Trace | Peak bytes | Span bytes | Frag. at peak | Max sampled frag. |
| --- | ---: | ---: | ---: | ---: |
| fixed24 | 192,720 | 256,968 | 0.00% | 3.86% |
| uniform | 232,557 | 369,576 | 15.52% | 27.52% |
| pareto | 219,507 | 338,952 | 4.13% | 10.43% |

A 24-byte request now occupies 32 bytes on both ISAs. The previous
16-byte RV64 header pushed it to 48 bytes after alignment. The compact
header holds 32-bit byte counts and offsets, so the aligned heap span
must be less than 4 GiB. The heap base can be above 4 GiB.

Blocks up to 256 bytes have exact-size bins. In a larger bin the allocator
searches until it finds a fit, then considers up to 15 more entries for a
closer fit. This reduces unnecessary splits without limiting how far it
can search for the first usable block.
