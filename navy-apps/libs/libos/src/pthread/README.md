# Navy pthread runtime

RV32, RV32E+A and RV64 Nanos programs include pthread
support by default. `legacy` and `pthread` are aliases for the same C build.
RV64 also has a [C++ sysroot](../../../../runtime/cxx/README.md) selected by
`cxx` or `cxx-pthread`. Build from the repository root with the pinned
Navy Newlib checkout present. Guest x86 and MIPS32 support is future work.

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

Returning from a worker is equivalent to calling `pthread_exit`. When the
initial thread calls `pthread_exit`, workers can keep running. The last
live thread on this path calls `exit(0)`. Returning from `main` or calling
`exit` ends the whole process without waiting for sibling threads to run
their cleanup handlers and destructors.

Both Newlib checkouts provide the same public pthread handle and lock layouts.
The C build uses the Navy pin in [the shared Makefile](../../../../Makefile).
The C++ build uses the separate GCC toolchain pin. Both compile this adapter
against their own Newlib headers and share
[the configuration switches](../../include/navy/pthread_config.h).
Both runtimes support `long long` in formatted input and output,
including on 32-bit targets where it occupies two words.
They use a 64-bit `time_t`. The C profile selects this layout in
[Newlib's configuration](../../../../scripts/runtime/time64/sys/config.h)
on ILP32 and applies two timezone corrections to private build copies.
Keep all translation units in one program on the same runtime profile.

Per-thread `__getreent` provides `errno` and Newlib scratch space. The heap,
standard streams and exit handlers remain process-wide. The `_r` wrappers
preserve the calling thread's error when passed a different reentrancy record.
Before the first thread creation attempt, internal locks record their owner
and recursion depth with ordinary loads and stores. The shared trap wrapper
enables atomic locking before either `pthread_create` or a direct Navy thread
request can start a worker. This preserves a stream lock held across creation
and avoids counting live threads or guessing when it is safe to switch back.

The C adapter also releases the per-thread powers of five cached by `strtod`.
The toolchain Newlib already does this in `_reclaim_reent`.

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

| Facility | Behaviour on RISC-V |
| --- | --- |
| Creation and exit | Join, detach, return values, early main-thread exit, caller-owned aligned stacks and kernel-managed guards |
| Locks | Normal, recursive and error-checking mutexes, reader/writer locks and spin locks |
| Coordination | Barriers, condition variables, once and thread keys |
| Waiting | Absolute realtime and monotonic deadlines. Include `<navy/pthread_clock.h>` for the explicit-clock functions on the older Newlib |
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
Libos permits 128 keys, four destructor passes, 32 atfork handlers and 4,096
simultaneous synchronisation objects per process. The table grows on demand
in chunks of 128. A program using no such objects allocates no chunks.
Wait queues retain their addresses as the table grows. Each process keeps
its chunks for reuse until exit or exec. Static mutexes and reader/writer
locks release their backing slot when idle. Explicitly initialised objects
retain theirs until destruction. miniSDL reserves two such
mutexes after initialisation and one condition variable while audio is
open. Resource exhaustion is reported to callers. Leave one thread slot
free for `execve` to stage its replacement image.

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

Each constructor resets its image, briefly locking and unlocking that
object before construction proceeds to the next slot. Unlocking leaves
the explicitly initialised mutex alive. A 1,024-slot table would therefore
run out in a single process, even with only one thread. The object count
alone tells us nothing about contention or peak simultaneous ownership.

The [miniSDL capacity test](../../../../tests/miniSDL-thread-test/main.c)
deliberately fills the table while holding the first mutex. It checks
recursive locking across growth and recovery after allocation failure.
The 4,096-slot limit is a test boundary, independent of the game's usage.

## Implementation references

The adapters use Newlib's [pthread layouts](../../../libc/include/sys/_pthreadtypes.h)
and [retargetable lock contract](../../../libc/include/sys/lock.h) directly.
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
