# Optional Navy C++ runtime

Navy supplies a static C++ runtime for each RISC-V Nanos-lite ABI. It
combines Newlib, libm, libstdc++, the C++ ABI runtime and the unwinder with
POSIX threads and static TLS. It uses GNU17, C++23, exceptions, RTTI,
little-endian byte order, software floating point and strict alignment.

| Navy ISA | Compiler architecture | ABI | Directory under `navy-apps/runtime/cxx/build/` |
| --- | --- | --- | --- |
| `riscv32` | `rv32ima_zicsr` | `ilp32` | `riscv32/` |
| `riscv32e` | `rv32ema_zicsr` | `ilp32e` | `riscv32e/` |
| `riscv64` | `rv64ima_zicsr_zifencei` | `lp64` | `pthread/` |

All three NEMU targets provide the A extension. RV32E uses the shared
`riscv32e-am-headless_defconfig` preset for AM and Nanos-lite.
Bare AM programmes have their own startup and freestanding runtime.

## Build and check

From the repository root, run the builder alone or run the full check, which
also builds the runtime if needed.

```bash
source scripts/setup-env.sh
bash tools/build-navy-cxx-runtime.sh riscv32
bash tools/build-navy-cxx-runtime.sh riscv32e
bash tools/check-navy-cxx.sh all
```

Both commands accept one ISA, default to `riscv64` and accept a leading
`--pthread` for older callers. The checker also accepts `all` to run the three
ABIs in sequence. The builder leaves the previous `build/sysroot/` intact.

The full check validates the library archives and boots both `cpp-runtime-test`
and `cpp-thread-test` in Nanos-lite. Each run uses a private writable disk
image and requires the final destruction marker and a good NEMU trap. The
runner uses a private NEMU configuration and removes its temporary
directory on exit. Set `KEEP_TEST_ARTIFACTS=1` to retain the logs and images.

Run `bash tools/check-nanos-threads.sh --cxx all` to exercise threads with
the interpreter on all three targets and the JIT on RV32 and RV64.

The ELF checker validates each archive member and requires a single static
TLS template in executables. It accepts the A extension and its components,
and rejects unsupported ISA extensions, oversized TLS alignment and mismatched
ABI flags. Pass `--isa riscv32` or `--isa riscv32e` for 32-bit inputs.
Its `--pthread` flag selects the default behaviour. Use
`python3 tools/check-navy-cxx-elf.py --legacy FILE` only to inspect previously
built RV64IM objects and executables without TLS.

The builder requires a working `riscv64-unknown-elf-` GCC **16.1.0** toolchain
and GNU build tools. The first build needs network access to fetch the
[GCC release](https://ftp.gnu.org/gnu/gcc/gcc-16.1.0/gcc-16.1.0.tar.xz)
for libgcc and libstdc++. The build generates the target headers and
`libgcc.mvars` locally and leaves the installed compiler unchanged.

Both Navy profiles build Newlib and libm from the same 4.6.0 release
in the pinned [newlib-navy](https://github.com/zzvsjs1/newlib-navy)
checkout under `navy-apps/libs/libc`. The shared
[filesystem adapter](../../libs/libos/src/posix.c) and
[directory record](../../libs/libos/sysroot/include/sys/dirent.h)
provide the same ABI to both profiles.

The build accepts the following environment overrides.

| Variable | Purpose |
| --- | --- |
| `CROSS_COMPILE` | Compiler/binutils prefix, default `riscv64-unknown-elf-` |
| `NAVY_CXX_BUILD_DIR` | Parent of the three ABI directories listed above |
| `JOBS` | Parallel library compilation jobs, default 8 |

Use absolute paths because configure and make change working directories
during the build. Each ABI directory contains its own build logs, sysroot,
lock and configuration fingerprint. Changes to the recipe, compiler or
platform headers invalidate stale products. Cleaning the entire
`runtime/cxx/build` directory removes all sysroots under it.

## Enable an application

Select the runtime before including Navy's shared Makefile.

```make
NAME = my-cpp-app
NAVY_RUNTIME = cxx-pthread
SRCS = main.cpp
include $(NAVY_HOME)/Makefile
```

Build the application from the repository root.

```bash
source scripts/setup-env.sh
make -C navy-apps/apps/my-cpp-app ISA=riscv64
```

The compatibility name `NAVY_RUNTIME=cxx` selects the same runtime. Both
names produce objects, archives and executables with the `<ISA>-cxx`
suffix. Navy rebuilds the OS and application-library adapters against the
matching headers. The sysroot supplies the C library and compiler runtime.

The application build prepares its sysroot automatically. Set
`NAVY_CXX_BUILD_DIR` to change the build location. To use a prepared sysroot
read-only, set `NAVY_CXX_SYSROOT` to its `riscv64-unknown-elf` directory.
The manifest must match the compiler, ISA, runtime profile and Newlib pin.
Rebuild prebuilt sysroots made before quick exit support. The builder
adds the C++ `noexcept` specifications to the installed Newlib declarations
without changing the upstream source tree.

## Runtime ownership

Navy retains process entry, argument/environment setup and its Nanos syscall
convention. Newlib owns allocation, C streams and normal exit registration.
The GCC C++ libraries own allocation, guards, RTTI and exception machinery.
libgcc supplies arithmetic helpers and stack unwinding. The Navy OS and
filesystem adapter archives are resolved before Newlib's optional fallbacks.

GCC's matching CRT registers unwind frames through `.preinit_array`, before
even priority global constructors. Navy registers Newlib's finalisation arrays
and enters its normal `exit` path after `main`. Both Newlib exit-registration
and exit-traversal objects enable dynamic callback blocks to avoid the default
32-callback limit without disabling Newlib's allocator.

In the C++ profile, the [quick exit adapter](src/quick_exit.cpp) shares one
process-wide `at_quick_exit` registry between C and C++ callers. It pops
handlers in reverse order, including handlers registered during shutdown.
An exception escaping a handler invokes `std::terminate`. `std::quick_exit`
ends with `std::_Exit`. Neither path runs normal exit handlers, destroys
automatic, static or thread-local objects, or flushes C streams.

All runtime C and C++ frames are built with unwind metadata. Keep that metadata
when adding libraries, particularly C callbacks that may propagate C++
exceptions. See GCC's [exception code-generation options](https://gcc.gnu.org/onlinedocs/gcc/Code-Gen-Options.html)
and [libstdc++ configuration options](https://gcc.gnu.org/onlinedocs/libstdc++/manual/configure.html).
Newlib hardware-misaligned access is explicitly disabled because NEMU traps
unaligned memory accesses even when a compiler classifies them as merely slow.

### Threaded runtime

The installed bare-metal compiler reports its original single-thread model.
The builder selects GCC's POSIX `gthr-posix.h` for the separate libgcc and
libstdc++ builds, then checks the generated thread headers. The
[Navy pthread configuration](../../libs/libos/include/navy/pthread_config.h)
is included before Newlib headers throughout the build. It also describes
the TLS and clock facilities that a bare-metal configure probe cannot run.
The [pthread adapter](../../libs/libos/src/pthread/README.md)
supplies the same key, lock, wait, cancellation and Newlib contracts.

The Nanos-lite loader installs the TLS template before constructors. Each
thread has its own exception state, C++ `thread_local` objects and Newlib
reentrancy record. GCC's `libsupc++/atexit_thread.cc` fallback uses an ordinary
exit callback, which can run after callbacks registered later. The
[TLS adapter](src/tls.c) supplies `__cxa_thread_atexit` and runs destructors
in reverse construction order. On worker return or `pthread_exit`, they run
before pthread key callbacks, including `std::notify_all_at_thread_exit`.
Returning from `main` or calling `std::exit` runs the caller's TLS
destructors before Newlib's process callbacks. This path ends the process
without running sibling threads' TLS destructors or pthread key callbacks.
Join those threads first if their cleanup matters. `_exit` remains immediate.

## Regression coverage and current limits

The program in `navy-apps/tests/cpp-runtime-test` covers the following cases.

- Vector growth and sorting, strings, unique/shared/weak ownership and globals.
- Over-aligned allocation, throwing/nothrow allocation failure, and local-static
  initialisation that throws once and succeeds on retry.
- Exceptions across separately compiled functions, the expected destructor
  order, RTTI, and unwinding through a Newlib C `qsort` callback.
- Integer/floating `to_chars`, `std::format`, software maths and console streams.
- File streams, directory creation/iteration, rename and removal, and ordinary
  error reporting for an unsupported permission operation.
- Priority-constructor exceptions, 96 exit callbacks and global destruction.
- C++23 `if consteval`, explicit object parameters, multidimensional
  subscripts, `byteswap`, `expected::transform`, `move_only_function`, `mdspan`,
  `flat_map`, `generator`, `views::zip`, `ranges::to`, `ospanstream` and `println`.
- Quick and immediate exit in child processes, including callback order,
  registration during shutdown, throwing callbacks and exit status.

The threaded program in `navy-apps/tests/cpp-thread-test` additionally
checks concurrent exceptions, shared static initialisation, 32-bit atomic
operations, packed byte and halfword updates, resource ownership across threads,
timed waits, 768 simultaneously held locks, 1,200 pairs of short-lived locks,
contended `call_once` retry, thread-exit notifications and TLS destruction
when returning from main, calling `std::exit` and calling `pthread_exit`.
It checks cleanup handlers, TLS and key destructors on deferred cancellation.
It also exercises cooperative `jthread` shutdown with a stop token and
callback, a latch, a binary semaphore, a reusable barrier, atomic wait and
notification, `async` and `future::get`.

### Atomic operations

AM and Navy deliberately omit `libatomic` for now to avoid maintaining
another cross-built runtime for each ABI. The supported integer widths in
the regression tests are 8, 16 and 32 bits on all three targets and 64 bits
on RV64. RV32 and RV32E have no 64-bit fallback such as `__atomic_fetch_add_8`.
The current RV64 compiler emits `__atomic_load_16` for a 16-byte structure,
and the 32-bit targets emit `__atomic_load`. These helpers are unavailable.
Other sizes requiring generic helpers can also fail to link.

The C++ profile tests libstdc++'s synchronised `atomic<shared_ptr<T>>` and
`atomic<weak_ptr<T>>` specialisations separately. They can transfer ownership
without a double-width atomic instruction.

### Other limits

These checks cover selected use cases. Full C++23 conformance is unverified.
The build disables libstdc++ backtraces, so `std::stacktrace` is unavailable.

Dynamic linking is unsupported. Threaded programs run on one emulated CPU.
Explicit `pthread_exit` and deferred
POSIX cancellation run cleanup handlers without unwinding automatic C++
objects. Use cooperative shutdown and return normally from C++ workers
that own resources in automatic objects. Locale support is
generic. The working directory remains the root. Permission changes, links
and entropy queries report `ENOSYS`. Library facilities that require missing
OS services may need additional adapters.
