# Scheduling and threads on Nanos-lite

NEMU exposes one CPU. A runnable thread can be pre-empted by the timer even
if the application never calls `yield`. Threads in one process share memory
and file descriptors. Processes in an application share a CPU budget. This
allows games and their workers to progress concurrently
on a single emulated instruction stream.

This release targets **RV32, RV32E and RV64**. Guest x86 (IA-32) and
MIPS32 support is future work. Their builds and behaviour are outside this
test matrix. The x86-64 **host** still runs the RISC-V JIT and native atomics.

## Runtime and binary compatibility

| `NAVY_RUNTIME` input | Guest targets | Runtime |
| --- | --- | --- |
| Default, `legacy` or `pthread` | RV32, RV32E and RV64 | C pthread, local-exec TLS and per-thread Newlib state |
| `cxx` or `cxx-pthread` | RV32, RV32E and RV64 | The same pthread implementation, POSIX gthreads, C++ TLS destructors, exceptions and atomics |

Navy builds one libos implementation for Nanos. The old profile names
select the same archives as their current counterparts. `ISA=native`
uses the host C library and pthread implementation.

The C profile also builds C++ clients such as
[net-api](../navy-apps/tests/net-api/socket.cpp) that only need language
features and inline utilities from `<type_traits>` and `<utility>`. They
keep Navy's C headers. Use the C++ profile on any of the three targets for
libstdc++, including `<cstdlib>`, exceptions and `std::thread`.

A process starts with just its main thread. Creating a worker is optional.
Before the first creation attempt, Newlib locks record ownership without
issuing an atomic read-modify-write. The runtime preserves lock depth across
the transition. A program can hold a stream lock while starting a worker.

The C build writes `build/<name>-<isa>` and the C++ build adds `-cxx`.
Both profiles use Newlib 4.6.0 and GCC 16.1.0. The C++ build includes
unwind tables, so link all objects against the same profile. Old static
executables without a TLS segment can run alongside new builds if they
match the target ABI and leave the stack guard page free. Recursive
library builds use `flock` from util-linux to serialise writers to the same
archive. See the
[pthread interface and limits](../navy-apps/libs/libos/src/pthread/README.md)
and the [C++ sysroot instructions](../navy-apps/runtime/cxx/README.md).

Build a C program from the repository root with

```bash
source scripts/setup-env.sh
make -j2 -C navy-apps/tests/thread-test ISA=riscv64 app
```

The following command boots that test using a matching RV64 NEMU configuration.
**Back up your data first.** The `update` target replaces the
[Navy image and selected directories](../navy-apps/README.md#file-system-image).
Run the private checks below instead if you want to keep your installed image.

```bash
make -j1 -C nanos-lite ARCH=riscv64-nemu FS_MODE=fat32 NANOS_INIT=thread-test \
    NEMUFLAGS=-b update run
```

Use `NANOS_INIT=games` for the five games. Let each application select its
usual runtime when building a mixed image.

## CPU time and focus

`NANOS_SCHED=fair` is the default. The focused application has weight four
and **each** runnable background application has weight one. With five busy
groups the target shares are 50%, 12.5%, 12.5%, 12.5% and 12.5%. With two
busy groups, the target shares are 80% for the foreground group and 20%
for the background group. A lone ready group has the entire CPU.

1. [The scheduler](src/scheduler.c) chooses the ready group with the least
   virtual runtime. A microsecond of foreground CPU costs one unit and a
   microsecond of background CPU costs four. A sub-microsecond segment
   costs at least one unit. Equal groups take turns.
2. Within a group, runnable threads take turns. Seven new workers divide the
   group's share with their parent. Ordinary `fork` keeps the same group.
3. [Thread accounting](src/thread.c) charges the running segment before
   blocking, exiting or changing focus. Waking groups start no earlier than
   the current minimum and retain outstanding service debt. Reusing a group
   slot discards the previous application's history.
   On a focus change a group may take one turn early to handle input.
   A blocked group waits until it becomes runnable. The early turn costs
   the usual amount and the group must win a regular turn before it can
   take another one early. Rapid focus changes cannot erase prior service.
4. On NEMU the AM CPU clock measures the emulation thread. A host scheduling
   pause does not consume a group's share. Timed sleeps use monotonic elapsed
   time. Calendar time has a separate clock. For absolute realtime waits,
   the runtime gets the wall and monotonic readings in one trap so a context
   switch cannot lengthen a timeout between samples. `times()` returns elapsed ticks
   and reports the process's accumulated CPU service in `tms_utime`. There
   is no separate kernel or reaped-child breakdown. The original raw
   `SYS_times(buf, 0, 0)` still returns a wrapping word of microseconds.

Newlib uses a signed 64-bit `time_t`. On 32-bit targets libos requests the
[`NANOS_TIME64` layout](../navy-apps/libs/libos/src/nanos_syscall_abi.h)
for `gettimeofday` and `clock_gettime`. The kernel writes eight bytes of
seconds and one native `long` of microseconds or nanoseconds. The ABI
excludes tail padding. The loader can run old and new programs together.
Rebuild all objects when changing a program's profile.

Previously built executables and raw `SYS_time` retain the native signed-long ABI
and its January 2038 limit on 32-bit targets. The original two-long layout
remains available with argument three set to zero. The internal clock pair
and monotonic wait deadlines use 64-bit microseconds.

For comparison, `NANOS_SCHED=foreground` prefers the foreground whenever it
can run. Background work can still unblock a sleeping foreground. Under
continuous foreground load this option can starve background work.

Nanos-lite requests `NEMU_SCHED_HZ=250` by default. Use `60` or `125` for a
longer quantum. Standalone NEMU still defaults to 60 Hz and device polling
has a separate 60 Hz cap. Timer signals set a pending flag. Delivery waits
for CPU execution boundaries, including the end of a JIT batch, and ticks
can coalesce. A nominal 4 ms period gives no hard latency guarantee. With
no runnable users the idle context keeps interrupts enabled. It consumes
host CPU because the virtual timer needs execution time to advance.

## Waiting, exit and memory

The trap handler checks conditions and registers waits while the kernel is
non-pre-emptible. It reschedules after the syscall leaves the filesystem or
lwIP. A blocked thread no longer competes for a CPU slice. The kernel checks
wait registrations on scheduling events. Sleep and word waits can complete
in the saved context. A descriptor operation that made no progress can
restart in its own address space when ready. Descriptor generations and
user-buffer checks prevent an old request from using a reopened file or
an unmapped page. A short transfer returns its byte count.

The [system call table](../navy-apps/libs/libos/src/syscall.h) documents the
three-register ABI. Navy uses `SYS_futex` (46) for both operations on a
process-private 32-bit word. The last argument selects the operation.

- `NANOS_FUTEX_WAIT` takes a [wait record](../navy-apps/libs/libos/src/nanos_thread_abi.h)
  and its size. Comparing the word and registering the wait form one kernel
  operation. If the word has changed, the caller gets `EAGAIN` immediately.
- `NANOS_FUTEX_WAKE` takes the word address and a maximum number of waiters.
  It returns the number woken. The caller must publish the new value before
  waking waiters, and each waiter must recheck its condition.

Rebuild applications with the matching Navy runtime. The separate wake
call (47) has been retired and returns `-ENOSYS`.

Large operations can still delay a timer. For example, opening a FAT32
archive verifies only the first read run (up to 128 KiB). A distant seek
checks each additional link in the existing FAT cache and stops at a
fragment before following the next chain entry. New directories start a
free-cluster search at the checked allocation hint. Page tables and heap
growth clear whole aligned words before the kernel installs a mapping.

Each process owns its address space, descriptors, TLS template and children.
Each thread has a trap frame, kernel stack, user stack, TLS, cancellation
state and one wait registration. The limits are 20 process slots and 64
thread slots system-wide. Each slot reserves a 32 KiB kernel stack. A
joinable thread that has exited still occupies a slot until joined or
detached. The idle context has its own stack. A worker normally receives
a 64 KiB user stack, an unmapped 4 KiB guard and a private TLS block.
The main stack is 32 KiB, including arguments and environment. `execve` leaves at
least 16 KiB below the aligned initial stack pointer. Exceeding that budget
returns `E2BIG` before the old process image is replaced.

Newlib temporarily disables cancellation in its internal stdio critical
sections, including when reading a buffered character. Explicit
`flockfile` and `ftrylockfile` only acquire the lock. When a critical section
contains a cancellation point, install a cleanup handler to unlock the
stream or disable cancellation until after `funlockfile`.

The first `pthread_setcancelstate` binds a word in the caller's static
TLS. Later calls change the word directly. The kernel keeps the pending
request and consults this same word before cancelling an operation or
waking a waiter. Unbound raw callers keep their state in the kernel.
A thread cannot unmap its TLS or rebind the word. If a raw caller bound a
different word first, pthread uses the system call to update it. Fork
inherits the private copy and exec starts enabled.

Returning from a worker runs `pthread_exit`. Unless this is the last live
thread, the kernel can release its TLS and kernel-managed user stack while
running on the kernel stack. Only the join result needs to survive.
Never return a pointer to the exiting thread's stack or TLS. A caller-supplied
stack remains the caller's responsibility. A join that would close a chain
of waiting threads returns `EDEADLK`.

The initial thread can call `pthread_exit` to leave workers running. When
the last live thread takes this path, the runtime calls `exit(0)`. Returning
from `main` or calling `exit` ends the whole process. Join workers first if
they must finish I/O or run destructors.

After `fork` only the caller survives in the child. `execve` needs a spare
thread slot to stage the new image and returns `EAGAIN` if none is free.
A successful load replaces all threads. A failed load preserves the previous
process. Retired address spaces are freed after a subsequent trap confirms
that the CPU has switched roots.

## Display, input and sound

F1 through F5 select ONScripter, PAL, FCEUX, Doom and Flappy Bird in the
games image. The kernel captures and restores the display on a focus change.
A background game updates its own backing store. In a miniSDL program,
keep video operations on the GUI thread. Workers can post events, and audio
callbacks run independently of drawing. The first use of either the event
queue or audio reserves both internal pthread mutexes for the lifetime
of the process. If reservation fails, miniSDL releases any partial
allocation and a later call can retry. Each audio open also needs one
condition variable until the device closes.

Games can allocate their own mutexes before calling `SDL_Init`. Each
`SDL_CreateMutex` allocation contains an independent recursive Navy lock
and consumes no slot in the process's pthread synchronisation table.
[ONScripter creates over 1,280](../navy-apps/libs/libos/src/pthread/README.md#why-onscripter-creates-over-1280-mutexes)
because each animation slot owns one, including empty slots. During
construction it locks and unlocks each slot in turn.

Each group has one PCM endpoint. The host plays only the focused endpoint.
Background streams consume virtual queue space at their configured rate so
writers still experience backpressure. A focus change discards stale queued
samples. Only complete interleaved S16 frames reach the host. Changing a
guest's submission size alone does not reopen an otherwise matching SDL
device. miniSDL converts unsigned 8-bit callbacks to signed 16-bit output
and accounts for the expanded size in device bytes. A single-block queue
can start refilling halfway through playback.

On an empty queue, miniSDL stages the first callbacks in its existing
buffer and submits them together to NDL. It starts playback as soon as
the batch reaches 80 ms of audio, rounded up to a whole callback. The
device capacity, the requested target, the 64 KiB buffer and the per-refill
budget of eight callbacks can all end a batch sooner. This requires no
timed wait. A callback containing 93 ms of audio goes straight to NDL.
During playback the worker rechecks the queue after rendering in case
focus changed and waits for space for a full block while one remains.
Closing a device from its own callback or with the audio lock held would
deadlock. `SDL_ShutdownAudio` reports failure in either case and the mixer
keeps its callback state alive. The GUI waits for events or timers without
servicing audio. A long draw or archive scan can run alongside the worker.

When Doom opens its own mixer it requests four blocks. At
44.1 kHz and 1,024 frames per block that is a target of 92.9 ms, up from
46.4 ms. This trades extra queued audio for tolerance of long refill gaps
at 60 Hz. An already open mixer keeps its owner's queue setting.
Mixing simultaneous sources and selecting a different output device are
future work.

## AM and emulated instructions

AM switches the thread pointer (`tp`), trap stack and guest page root.
All three RISC-V targets use word LR/SC and AMOs from the A extension.
RV64 also supports doubleword operations.
Both AM and Navy currently omit `libatomic` to keep the runtime build simple.
See the [supported atomic widths](../navy-apps/runtime/cxx/README.md#atomic-operations)
before using wide atomics.

The runtime uses local-exec TLS. The loader validates the
`PT_TLS` template and initialises each thread before it becomes runnable.
TLS is available in main-program constructors. AM sets up a normal C
argument for worker entry. AM and Nanos builds for `ARCH=riscv32e-nemu`
use the ILP32E ABI and `riscv32e-am-headless_defconfig`.
The loader checks the [RISC-V ELF flag `EF_RISCV_RVE`](https://riscv-non-isa.github.io/riscv-elf-psabi-doc/)
before mapping a segment. RV32 and RV32E share the same ELF class and
machine ID, but their Nanos traps read the call number from `a7` and `a5`
respectively. The check applies to old and new executables.

All three targets have fixed 32-bit instructions. The interpreter and RV32
JIT share the same fetch checks. A page with no execute permission causes
an instruction page fault. A valid translation outside RAM causes an
instruction access fault without reading a device register. The low two
bits of `mepc` are zero on both CSR writes and trap entry, including before
`mret`. [The bare-metal fetch test](../am-kernels/tests/cpu-tests/tests/riscv/riscv-fetch-fault.c)
checks the saved PC, `mtval`, device exclusion and trap return.

The RV32E interpreter has sixteen integer registers. It traps on reserved
high-register encodings and doubleword AMOs. AM uses `amoswap.w.aqrl`
on all three targets. The bare-metal tests also check that AM restores
the RV32E register configuration after a manual switch to RV32.

A standalone AM image has no Nanos scheduler, Navy startup code or pthread
runtime. The Navy port of AM is different. For example, FCEUX links against
`navy-apps/libs/libam` and runs as a Nanos process.

On the single RISC-V hart, trap return compares the complete `satp` value
and checks for page-table edits before reusing cached translations. A root
change or an AM edit requires a full fence. Nanos also invalidates its own
direct edits.

The [physical-memory implementation](../nemu/src/memory/atomic.c) validates
guest access, alignment and translations before a read-modify-write.
On x86-64 it uses host atomic operations for supported aligned RAM operands.
Both JITs return to the interpreter for the atomic operation. They keep
interpreting while an LR reservation is live so even a same-value store
reaches the invalidation hook. An SC, an overlapping write or a trap
clears the reservation. Bare-metal code that branches away after LR can
therefore spend longer in the interpreter.
The host uses sequentially consistent operations, which also cover acquire
and release requests. Guest exceptions, reservations, DMA writes
and code-cache invalidation still belong to NEMU. `NEMU_ATOMIC_STATS=1`
reports native and serial counts, plus store-conditional results.
Memory tracing records an AMO's old and new values, the value loaded by
LR and any successful SC. A failed SC leaves no write in the trace.

Instruction fetch and page-table walks check that the full word fits in
RAM before reading it. A failed check raises a guest access fault without
issuing a device read. Ordinary loads and stores use the board's bus rules.
The RV64 JIT checks a second slot on a dispatcher miss so two active
blocks that hash to the same index can coexist. Generated jumps keep their
single guarded probe. Eviction invalidates all links to the replaced block.

The instruction checks use the following manual sections. The compiler's
ELF records and generated code determine the target TLS layout.

- RISC-V Unprivileged ISA 20260120, §§1.2, 3.1–3.2 and 13.1–13.4 on harts,
  register encodings for the E base, Zalrsc and Zaamo.
- RISC-V Privileged ISA 20260120, §§3.1.1, 3.1.6, 3.1.9, 3.1.14, 3.2.1,
  3.3.2–3.3.3, 12.1.11 and 12.2.1 on `misa`, traps and translation.

For future guest ports, the relevant references are

- Intel 64 and IA-32 SDM 325462-091US, volume 3A §§3.4.3, 5.10.4, 7.12.1,
  10.2.1 and 11.1 and the volume 2 IRET instruction reference.
- MIPS32 volume II-A MD00086 revision 6.06, ERET, LL, SC, SYNC and the
  RDHWR register list in table 5.4.

## Private checks

In both runners, `all` selects the three RISC-V targets.
Run from the repository root with the cross-compilers,
SDL2 development files, Python 3.10 or later, rsync and the prepared
NEMU SoftFloat checkout. The first two runners use private source copies,
build directories, disk images and logs. They check the selected engine, the
guest markers and the final trap. The atomic runner also checks host and
guest disassembly. The thread runner checks the TLS program header and
the local-exec relocations emitted for each target's C test object.
Its [miniSDL test](../navy-apps/tests/miniSDL-thread-test/main.c) fills
the pthread table before exercising independent SDL locks. Its
[wait test](../navy-apps/tests/wait-test/main.c) checks directory rewinds
and compares metadata obtained by pathname and file descriptor.
It also boots a single-process program with no pthread calls and
checks that the scheduler reports exactly one application thread. This
workload must issue no atomics. The other workloads must use host atomics.
No workload may fall back to software atomics on the test host.

```bash
JOBS=2 bash tools/check-nemu-atomics.sh all
JOBS=2 bash tools/check-nanos-threads.sh all
JOBS=2 bash tools/check-navy-cxx.sh all
JOBS=2 bash tools/check-nanos-threads.sh --cxx all
JOBS=2 bash tools/check-nanos-threads.sh --cxx --after-2038 all
```

The [runtime builder](../navy-apps/tests/toolchain-test/README.md) fetches
the pinned sources and caches the installed libraries across runs.
The runners delete their private build trees, images and logs when they
exit. Set `KEEP_TEST_ARTIFACTS=1` to keep these files for diagnosis.
To test all C and C++ targets together, use
`JOBS=2 bash tools/check-nanos-threads.sh --cxx all`.
The `--after-2038` option advances only the private emulator's calendar clock
by 7,300 days. The test checks for positive calendar seconds above
`INT32_MAX`. Both modes exercise the 2040 summer and winter time conversions,
absolute deadlines and the original and wide raw clock layouts.

Additional focused checks include

```bash
make -C nanos-lite/tests/scheduler test
make -C nanos-lite/tests/mm test
make -C nanos-lite/tests/fs-ipc test
make -C nanos-lite/tests/fat32 test-riscv
bash tools/check-nemu-audio-ring.sh
bash tools/check-framebuffer-backing-store.sh
bash tools/check-input-devices.sh
bash tools/check-minisdl-waits.sh
python3 tools/test_check_navy_cxx_elf.py
python3 -B tools/nanos-tests/test_games.py
```

See [IPC verification](IPC.md#verification) and
[network verification](README.md#ipv4-networking) for additional
multi-application checks. Run shared builds sequentially.

## Measure a workload

For a single process that never creates a worker, run

```bash
SINGLE_TEST_SCALE=10 JOBS=2 bash tools/check-nanos-threads.sh all
```

One [round](../navy-apps/tests/single-test/main.c) runs 2.5 million
integer iterations, 1,000 `getpid` calls, 1,000 allocation, resize and free
cycles and 200 seek/read pairs. `workload_us` sums the four timed sections.
The log records each section separately. The runner checks the requested
scale, positive timings, one application thread and zero guest atomics.

Enable `NANOS_SCHED_STATS=1` when building the kernel to print periodic
group counters, focus-to-dispatch latency, thread exit summaries and the
allocator high-water mark. These diagnostics add work and are off by
default. The page counts cover the guest page allocator. They exclude
static kernel data, the emulator, host mappings and file caches.

The [games probe](../tools/nanos-tests/games.py) takes an existing RV64 JIT
emulator, a statistics-enabled `games` kernel and a full FAT32 image supplied
by the user. Enable SDL audio in NEMU and disable `CONFIG_AUDIO_DUMMY` so
the callback drains a real ring. The probe uses SDL's headless drivers and
injects F2–F5 and F1 through SDL. No physical display or speaker is involved.
It checks the order and matching dispatch of every key, background CPU
progress for all five applications, and the final partial audio interval.

```bash
python3 tools/nanos-tests/games.py nemu/build/riscv64-nemu-interpreter \
    nanos-lite/build/nanos-lite-riscv64-nemu.bin navy-apps/build/ramdisk.img
```

The probe sets `NEMU_DISK_SNAPSHOT` to the image path. NEMU opens this file
read-only and maps it privately. Guest writes remain readable within the run
and disappear at shutdown. Keep the backing image unchanged during a run.
The image must contain whole 512-byte sectors. An invalid explicit snapshot
fails the boot. Leave the variable unset for a normal persistent game disk.

For a repeatable CPU load, use `GROUP_TEST_MS=33000 NEMU_SCHED_HZ=250 JOBS=2
bash tools/check-nanos-threads.sh riscv64`. The group test counts completed
chunks of 4,096 integer iterations per worker and sums them after joining.
The reported chunks per second use NEMU's total execution time, including
guest boot and teardown. Compare the same image, engine and host conditions.
JIT instruction rate also counts kernel work.

## Interpreting the results

With five continuously runnable groups the [scheduler test](tests/scheduler/test_scheduler.c)
expects 400 foreground selections and 100 per background group over 800
equal-length turns. With variable-length turns, compare CPU time during
the interval in which all twelve workers are runnable. Counting dispatches
alone can hide a long-running background thread.

Each calendar setting covered five C workloads on five RISC-V execution
configurations plus two RV64 C++ boots. The groups in the short tests received
the following shares of measured CPU time.

| Calendar | Boots | Foreground | Each background group |
| --- | ---: | ---: | ---: |
| Normal | 27 | 49.92–50.07% | 12.44–12.56% |
| Advanced by 7,300 days | 27 | 49.96–50.06% | 12.45–12.55% |

All ten single-process boots reported one application thread and zero
guest atomic operations. These counters check the execution path. They
do not measure the cost of TLS, ordinary lock bookkeeping or timer delivery.

For a speed comparison, keep three cases separate. Run the original program
on its original system, run that same binary on the updated system, then
rebuild the program with the current libraries. Keep the timer rate fixed
when isolating library cost. Report both the four timed sections and total
NEMU execution time. Alternate the order of runs and avoid simultaneous
builds. On bare metal the same comparison isolates NEMU from an AM rebuild.

Earlier multi-application measurements used separate runtime profiles.
The full timing comparison after consolidation remains open. The 250 Hz
default is a scheduling choice, with no guaranteed time to presentation or
audio playback.
