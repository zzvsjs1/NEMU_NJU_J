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

## Reference run

Both guests ran under NEMU with JIT enabled and JIT counters disabled.
Throughput includes emulator overhead and varies by host. Use the same
host when comparing revisions.

| ISA | Trace | malloc/s | Calls/s | Median CPU µs | Min–max µs |
| --- | --- | ---: | ---: | ---: | ---: |
| RV32 | fixed24 | 8,749,349 | 17,498,431 | 29,962 | 29,406–30,237 |
| RV64 | fixed24 | 17,973,808 | 35,947,068 | 14,585 | 14,496–14,788 |
| RV32 | uniform | 7,693,039 | 15,385,843 | 34,076 | 33,393–34,345 |
| RV64 | uniform | 15,845,502 | 31,690,522 | 16,544 | 16,308–16,735 |
| RV32 | pareto | 8,335,061 | 16,673,175 | 31,445 | 31,286–32,168 |
| RV64 | pareto | 15,502,218 | 31,010,114 | 16,907 | 16,341–20,785 |

| ISA | Trace | Peak bytes | Span bytes | Utilisation | Frag. at peak | Mean frag. | Max sampled frag. |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| RV32 | fixed24 | 192,720 | 256,968 | 75.00% | 0.00% | 2.03% | 3.83% |
| RV64 | fixed24 | 192,720 | 385,440 | 50.00% | 0.00% | 5.42% | 10.05% |
| RV32 | uniform | 232,557 | 384,168 | 60.54% | 24.38% | 26.16% | 34.41% |
| RV64 | uniform | 232,557 | 470,528 | 49.42% | 44.62% | 42.08% | 57.74% |
| RV32 | pareto | 219,507 | 356,552 | 61.56% | 7.21% | 12.40% | 18.61% |
| RV64 | pareto | 219,507 | 435,312 | 50.43% | 9.61% | 17.39% | 27.91% |

The fixed-size case provides a layout check. A 24-byte request plus an
8-byte RV32 header occupies 32 bytes. With a 16-byte RV64 header, rounding
to 16-byte alignment brings the same request to 48 bytes.
