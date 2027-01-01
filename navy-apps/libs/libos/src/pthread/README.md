# Navy pthread runtime

RV32, RV32E and RV64 Nanos programs include pthread
support by default. `legacy` and `pthread` are aliases for the same C build.
Each ABI also has a [C++ sysroot](../../../../runtime/cxx/README.md) selected by
`cxx` or `cxx-pthread`. Build from the repository root. Guest x86 and MIPS32
support is future work.

```bash
source scripts/setup-env.sh
make -C navy-apps/tests/thread-test ISA=riscv64 app
```

The tests require a Nanos-lite image with the program installed as
`/bin/thread-test`. The fork test executes that path again in the child.

## Shared contract

Each user thread has a kernel thread, its own stack and native static TLS
loaded from `PT_TLS`. The main thread has TLS before constructors run. Worker
entry calls only the user routine and thread teardown. A positive TID is local
to its process. A joinable thread retains its result and one kernel slot
until a successful join or detach. The result must outlive the worker's
stack and TLS.

After a worker returns, the runtime calls `pthread_exit` with its result.
Returning normally lets C++ destroy automatic objects first. An explicit
`pthread_exit` or deferred cancellation runs cleanup handlers, C++ TLS
destructors and key destructors without unwinding C++ stack objects.
When the initial thread calls `pthread_exit`, workers can keep running. The last
live thread on this path calls `exit(0)`. Returning from `main` or calling
`exit` ends the whole process without waiting for sibling threads to run
their cleanup handlers and destructors.

The C and C++ builds use the same Newlib 4.6.0 sources from
`navy-apps/libs/libc` and share the
[pthread configuration](../../include/navy/pthread_config.h).
Newlib provides the public pthread types, reentrancy records and locking
hooks. The implementation in this directory maps those interfaces to
Nanos-lite threads, waits and TLS. Both builds support `long long` in
formatted input and output and use 64-bit `time_t` on all three ABIs.
Keep all translation units in one program on the same runtime profile.

### Newlib state and streams

Each thread has a `struct _reent` in static TLS. Newlib uses `__getreent` to
locate its `errno` and scratch space. The heap, standard streams and exit
handlers remain process-wide. When an `_r` call receives another record,
success preserves both error values and failure updates only the supplied
record. The [thread test](../../../../tests/thread-test/main.c) checks both
cases with `_read_r`. Newlib's generic syscall adapters use a global
`errno`, which cannot preserve this behaviour.

Newlib 4.6.0 also offers `--enable-newlib-reent-thread-local`. It splits the
record into TLS variables, leaves `struct _reent` incomplete and defines both
`_REENT` and `_GLOBAL_REENT` as null. This prevents callers from supplying a
separate record. It also removes the distinction between the global stream
walk and the null-context lock walks. Navy keeps the record-based ABI.

Newlib's ordinary and recursive lock hooks share the same recursive Navy
lock implementation. Both sets of entry points remain available to libc.
Before the first thread creation attempt, internal locks record their owner
and recursion depth with ordinary loads and stores. The shared trap wrapper
enables atomic locking before either `pthread_create` or a direct Navy thread
request can start a worker. This preserves a stream lock held across creation
and avoids counting live threads or guessing when it is safe to switch back.

On thread exit, Newlib's `_reclaim_reent` releases the thread's scratch
space, including the powers of five cached by `strtod`.

Newlib handles `fflush(stream)` directly. Libos intercepts three operations
in the pinned Newlib release.

| Hook | Reason |
| --- | --- |
| `__sinit` | A new reader needs the cleanup callback even when a sibling holds the table lock in a close callback. |
| `__sfp` | The lock constructor has no error return. Release the reserved slot if its lock allocation failed. |
| `_fwalk_sglue` | Select and pin streams safely during global flush and input refill. Other walks stay with Newlib. |

An explicit `fflush(NULL)` flushes the process's writable streams, including
memory streams, and reports the first failure in the caller's `errno`.
It also asks Newlib to undo read-ahead on available, seekable input files.
This keeps offsets shared across `fork` at the next unread byte. Busy readers
are skipped because they may be waiting for the caller to write to a pipe.
When waiting for a stream owned by another thread, the runtime keeps its
lock alive across `fclose` and releases the table lock before waiting. If
the owner closes a recursively locked stream, waiting flushers wake and
skip the retired stream. They cannot flush a new file in the reused slot.
Opening a stream requires an independent lock. If allocation fails,
`fdopen` returns `NULL` with `ENOMEM` and leaves the descriptor open.
Startup aborts if a standard stream cannot obtain its own lock. These
streams may outlive the initial thread.

Newlib protects its own stdio critical sections against cancellation.
Explicit `flockfile` and `ftrylockfile` leave the caller's cancellation
state unchanged. If a cancellation point falls inside the locked region,
register an unlock cleanup handler or disable cancellation until release.

Implicit line flushing during input skips busy streams so a reader can
drain a pipe even while its writer holds the stream lock.

At process exit, Newlib also flushes available inputs and outputs. Its final walk
uses nonblocking locks so a sibling blocked in `fgetc` cannot stall exit.
It skips busy streams and stops if the stream table is busy. The kernel
closes all descriptors. Join writers and flush their streams explicitly
before exit when the application needs to guarantee delivery.

### Supported interfaces

| Facility | Behaviour on RISC-V |
| --- | --- |
| Creation and exit | Join, detach, return values, early main-thread exit, caller-owned aligned stacks and kernel-managed guards |
| Locks | Normal, recursive and error-checking mutexes, reader/writer locks and spin locks |
| Coordination | Barriers, condition variables, once and thread keys |
| Waiting | Absolute realtime and monotonic deadlines. Include `<navy/pthread_clock.h>` for explicit-clock functions outside GNU and POSIX Issue 8 modes |
| Cancellation | Deferred only. Cleanup handlers run in reverse order before key destructors. A cancelled condition wait first reacquires its mutex |
| Cancellation points | Explicit test, join, condition waits, file and socket operations, poll, sleep and child wait |
| Fork | Prepare handlers run in reverse order, parent and child handlers in registration order. Only the caller survives in the child |
| Unsupported options | Process sharing, asynchronous cancellation, thread signals, names, realtime scheduling and per-thread CPU clocks |

Cancellation preserves any completed short transfer. Public `open`, `read`,
`write` and `close` check for pending cancellation. Newlib's internal
reentrant calls return to their callers so they can release reserved streams
and temporary buffers before the next cancellation point. Lock handoff skips
expired mutex and reader/writer waiters even when the timed-out thread has
yet to run again. A single clock request samples uptime and wall time in
sequence while the kernel holds off scheduling. The runtime converts a
realtime deadline once, so later wall-clock adjustments do not retime a
pending wait. Unsupported options return `ENOTSUP` where exposed. The pinned
headers do not expose robust mutexes.

The [kernel ABI limits](../nanos_thread_limits.h) set a 16 KiB minimum stack,
a 64 KiB default stack, a one-page default guard and 64 threads system-wide.
Libos permits 128 keys, four destructor passes and 32 atfork handlers.
Leave one thread slot free for `execve` to stage its replacement image.

Each process has a [synchronisation table](sync.c) that maps Newlib's
32-bit pthread handles to object state and wait queues. Mutexes, condition
variables, reader/writer locks and barriers share a limit of 4,096 slots.
The table allocates chunks of 128 slots on demand so existing wait queues
keep their addresses. The process retains the chunks until exit or exec.
Static mutexes and reader/writer locks release their slots when idle.
Explicitly initialised objects retain theirs until destruction.

The first use of the miniSDL event queue or audio subsystem reserves two
internal pthread mutexes. Each audio open also needs a condition variable
until close. Calling `SDL_CreateMutex` alone allocates no table slots.

After a multithreaded fork, avoid inherited library and application locks in
the child and use async-signal-safe operations until exec. Atfork callbacks
can coordinate application-owned state.

## Why ONScripter creates over 1,280 mutexes

The games image starts one ONScripter process. Before `SDL_Init`, its
constructor allocates 1,000 ordinary sprites, 256 transformed sprites and
16 textures. These arrays alone contain 1,272 `AnimationInfo` objects.
Another 14 direct members and three effects in the base class bring
the minimum to 1,289. Even an empty slot calls
[`SDL_CreateMutex`](../../../libminiSDL/src/general.c) to create its own
recursive mutex.

Each constructor briefly locks its own image during reset. All 1,289
mutexes remain alive after construction. On Navy each SDL mutex embeds a
[NavyMutex](../../include/navy/mutex.h) in its own allocation. It uses the
same recursive [NavyLock](lock.c) as Newlib and consumes no pthread table
slot. Native builds use the host's recursive pthread mutex.

The 16-byte Navy mutex holds a 12-byte lock and a count of users. Each
thread counts once across all recursive levels, from before waiting until
its last unlock finishes waking a sleeper. This lets `SDL_DestroyMutex`
detect a busy mutex even between release and the next acquisition.
Callers must prevent new operations before freeing a mutex. Contending
threads sleep on the lock's own address without a FIFO handoff guarantee.

We booted ONScripter (`80e7c1c`) in NEMU and sampled Newlib's
`mallinfo().uordblks` on entry to `main`, after the constructors and
before loading a script. The same link-time probe counted 1,289 live SDL
mutexes and at most one held at a time on each target. The earlier miniSDL
implementation (`a349cf9`) allocated 11 pthread table chunks during
construction. The embedded locks needed none. The figures cover the
entire allocated heap at that point.

| Target | Heap before (bytes) | Heap after (bytes) | Saving (bytes) |
| --- | ---: | ---: | ---: |
| RV32 and RV32E | 383,556 | 348,724 | 34,832 |
| RV64 | 476,688 | 420,192 | 56,496 |

The [miniSDL capacity test](../../../../tests/miniSDL-thread-test/main.c)
fills the pthread table, then holds 4,097 independent SDL locks at once.
It covers recursion across the first thread creation, competing waiters,
invalid unlocks and busy destruction. It also checks that failed event and
audio initialisation can be retried as pthread slots become available.
Run `bash tools/check-nanos-threads.sh all` from the repository root to
exercise these cases on all three RISC-V targets. The suite runs without
ONScripter or game data.

## RV64 Newlib 4.6.0 comparison

An isolated NEMU probe created four workers per round for eight rounds.
Each worker checked that its `errno` was private, then ran 100 pairs of
`strtod` and `snprintf` calls before joining the others at a barrier.
The prototype used `--enable-newlib-reent-thread-local` and an experimental
adapter restricted to the current thread's context. It could run this probe
but could not compile the separate-record case in `thread-test`.

| Configuration | TLS bytes per thread | Loadable bytes | Peak pages | JIT ms | Interpreter ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Baseline `43e28a7` | 2,440 | 101,744 | 1,589 | 50.310 | 785.759 |
| Simplified adapters | 2,440 | 101,712 | 1,589 | 50.624 | 785.563 |
| Experimental Newlib TLS | 2,188 | 99,696 | 1,589 | 49.672 | 784.260 |

TLS is `PT_TLS.p_memsz` and loadable bytes sum `PT_LOAD.p_filesz`.
Peak pages cover the entire Nanos-lite allocator. All three configurations
needed one 4 KiB page per thread for TLS. Each of the 512 workers per
configuration returned all 17 allocated pages, including its 64 KiB stack.
Timings are guest elapsed medians over 11 JIT and five interpreter runs
with rotating execution order. The ranges overlapped in both engines.

## Implementation references

The adapters use Newlib's [pthread layouts](../../../libc/upstream/newlib/libc/include/sys/_pthreadtypes.h)
and [retargetable lock contract](../../../libc/upstream/newlib/libc/include/sys/lock.h) directly.
The following musl 1.2.6 sources informed the synchronisation design. The Navy
implementation uses its own syscall ABI and the existing Newlib types.

- [Once](https://sources.debian.org/src/musl/1.2.6-1/src/thread/pthread_once.c)
  resets an interrupted initialisation and wakes contenders. Navy also tags
  an in-progress initialisation with the fork generation so the child can
  retry after a different thread disappeared.
- [Condition waits](https://sources.debian.org/src/musl/1.2.6-1/src/thread/pthread_cond_timedwait.c)
  use stack-resident waiter nodes for private conditions. Navy serialises
  registration and mutex release under one metadata lock. Kernel compare
  and sleep prevents a lost signal after that lock is released. A cancelled
  recipient can pass a single signal to another eligible waiter that was
  already in the queue when the signal was sent.
- [Cancellation](https://sources.debian.org/src/musl/1.2.6-1/src/thread/pthread_cancel.c)
  and [thread exit](https://sources.debian.org/src/musl/1.2.6-1/src/thread/pthread_create.c)
  illustrate cancellation state and teardown ordering. The Nanos-lite kernel
  tracks pending requests and interrupts cancellable waits with `ECANCELED`.
  Libos handles cleanup and Newlib reclamation. On non-final thread exit,
  the kernel releases the user TLS and any kernel-managed user stack while
  running on the thread's reserved kernel stack.

These are the tested interfaces and limits. Full POSIX conformance would
require a separate validation program.
