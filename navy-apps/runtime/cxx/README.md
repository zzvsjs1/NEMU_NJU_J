# Optional Navy C++ runtime

Navy supplies one static C++ runtime for RV64 Nanos-lite applications. It
combines Newlib, libm, libstdc++, the C++ ABI runtime and the unwinder with
POSIX threads and static TLS. It uses GNU17, C++23, exceptions, RTTI,
`rv64ima_zicsr_zifencei`, little-endian `lp64`, software floating-point and
strict alignment. Applications that never start a worker use the same runtime.

## Build and check

From the repository root, run the builder alone or run the full check, which
also builds the runtime if needed.

```bash
source scripts/setup-env.sh
bash tools/build-navy-cxx-runtime.sh
bash tools/check-navy-cxx.sh
```

The builder writes to `navy-apps/runtime/cxx/build/pthread/`. It accepts
`--pthread` for older callers. It leaves the previous `build/sysroot/` intact.

The full check validates the library archives and boots both `cpp-runtime-test`
and `cpp-thread-test` in Nanos-lite. Each run uses a private writable disk
image and requires the final destruction marker and a good NEMU trap. The
runner restores the selected NEMU configuration and prints the log directory.
Run it separately from other builds using the same NEMU checkout.

To exercise the prepared runtime with both the interpreter and the JIT, run
`bash tools/check-nanos-threads.sh --cxx riscv64`.

The ELF checker validates each archive member and requires a single static
TLS template in executables. It accepts the A extension and its components,
and rejects unsupported ISA extensions, oversized TLS alignment and mismatched
ABI flags. Its `--pthread` flag selects the default behaviour. Use
`python3 tools/check-navy-cxx-elf.py --legacy FILE` only to inspect previously
built RV64IM objects and executables without TLS.

The builder requires a working `riscv64-unknown-elf-` GCC **16.1.0** toolchain,
GNU build tools and the corresponding RISC-V toolchain source/build tree.
It reads the following pinned source revisions without downloading sources
or changing the installed compiler.

| Component | Revision |
| --- | --- |
| GCC, libstdc++ and libgcc | `6afcc4f6da931eb93f3ab001a0dd9650ea71d1ea` |
| Newlib and libm | `8ba4275b83ec27529f67e0d477611fa6d8d6e6bd` |

By default, the source tree is the sibling `../riscv-gnu-toolchain`, with GCC
and Newlib checked out under `gcc` and `newlib`. The existing configured GCC
build under `build-gcc-newlib-stage2/gcc` supplies generated target headers and
`libgcc.mvars`. Keep the source revisions and compiler build consistent. See
the [RISC-V toolchain build instructions](https://github.com/riscv-collab/riscv-gnu-toolchain)
for preparing a bare-metal compiler and its build tree.

The build accepts the following environment overrides.

| Variable | Purpose |
| --- | --- |
| `RISCV_TOOLCHAIN_SOURCE` | Toolchain tree containing the pinned `gcc` and `newlib` sources |
| `RISCV_GCC_BUILD` | Matching configured GCC directory containing `libgcc.mvars` |
| `CROSS_COMPILE` | Compiler/binutils prefix, default `riscv64-unknown-elf-` |
| `NAVY_CXX_BUILD_DIR` | Parent of the generated `pthread/` directory |
| `JOBS` | Parallel library compilation jobs, default 8 |

Use absolute paths because configure and make change working directories
during the build. The `pthread/` directory contains the build logs, sysroot,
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
names produce objects, archives and executables with the `riscv64-cxx`
suffix. Navy rebuilds the OS and application-library adapters against the
matching headers and rejects separate `libc` and `compiler-rt` dependencies.

For a custom build directory, set
`NAVY_CXX_SYSROOT="$NAVY_CXX_BUILD_DIR/pthread/sysroot/riscv64-unknown-elf"`
in the application build environment. The manifest check rejects an old
single-thread sysroot. `check-navy-cxx.sh` sets the matching path automatically.

## Runtime ownership

Navy retains process entry, argument/environment setup and its Nanos syscall
convention. Newlib owns allocation, C streams and exit registration.
The GCC C++ libraries own allocation, guards, RTTI and exception machinery.
libgcc supplies arithmetic helpers and stack unwinding. The Navy OS and
filesystem adapter archives are resolved before Newlib's optional fallbacks.

GCC's matching CRT registers unwind frames through `.preinit_array`, before
even priority global constructors. Navy registers Newlib's finalisation arrays
and enters its normal `exit` path after `main`. Both Newlib exit-registration
and exit-traversal objects enable dynamic callback blocks to avoid the default
32-callback limit without disabling Newlib's allocator.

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

The threaded program in `navy-apps/tests/cpp-thread-test` additionally
checks concurrent exceptions, shared static initialisation, 32-bit and 64-bit
atomics, packed byte and halfword updates, resource ownership across threads,
timed waits, 768 simultaneously held locks, 1,200 pairs of short-lived locks,
contended `call_once` retry, thread-exit notifications and TLS destruction
when returning from main, calling `std::exit` and calling `pthread_exit`.

The runtime targets RV64 only. Dynamic linking is unsupported. Threaded
programs run on one emulated CPU. Explicit `pthread_exit` and deferred
POSIX cancellation run cleanup handlers without unwinding automatic C++
objects. Use cooperative shutdown and return normally from C++ workers
that own resources in automatic objects. Locale support is
generic. The working directory remains the root. Permission changes, links
and entropy queries report `ENOSYS`. Library facilities that require missing
OS services may need additional adapters.
