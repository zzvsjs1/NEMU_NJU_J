# Optional Navy C++ runtime

`NAVY_RUNTIME=cxx` supplies a matching static Newlib, libm, libstdc++, C++ ABI
runtime and unwinder for RV64 Nanos-lite programmes. It uses GNU17 for C and
C++23 for C++, with exceptions and RTTI enabled. Existing applications default
to `NAVY_RUNTIME=legacy` and keep their bundled runtime.

The target is exactly `rv64im_zicsr_zifencei`, ABI `lp64`, with software
floating-point, strict alignment and one thread. The libraries do not require
the A, C, F or D instruction extensions. This is a usable runtime profile, not
a claim of complete C++23 library or operating-system conformance.

## Build and check

From the repository root:

```bash
bash tools/build-navy-cxx-runtime.sh
bash tools/check-navy-cxx.sh
```

The second command also builds the runtime if needed, checks the libraries'
ELF attributes, builds the regression programme and boots it inside Nanos-lite.
It uses a private writable disk image, requires the final destruction marker
and a good NEMU trap, and restores the selected NEMU configuration. Logs remain
in the temporary directory printed by the command.

The builder requires a working `riscv64-unknown-elf-` GCC **16.1.0** toolchain,
GNU build tools and the corresponding RISC-V toolchain source/build tree.
It does not download sources or modify the installed compiler. The pinned
source revisions are:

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

These environment variables select other locations:

| Variable | Purpose |
| --- | --- |
| `RISCV_TOOLCHAIN_SOURCE` | Toolchain tree containing the pinned `gcc` and `newlib` sources |
| `RISCV_GCC_BUILD` | Matching configured GCC directory containing `libgcc.mvars` |
| `CROSS_COMPILE` | Compiler/binutils prefix; defaults to `riscv64-unknown-elf-` |
| `NAVY_CXX_BUILD_DIR` | Generated library build directory |
| `JOBS` | Parallel library compilation jobs; defaults to 8 |

Use absolute values for directory overrides: configure and make change working
directories during the build. Generated libraries and headers normally live in
`navy-apps/runtime/cxx/build/sysroot/riscv64-unknown-elf`. Build logs are under
`navy-apps/runtime/cxx/build/logs`. Recipe, compiler and header fingerprints
invalidate stale products. Removing `runtime/cxx/build`, including via the
runtime's `make clean`, requires a library rebuild.

## Enable an application

Set the profile before including Navy's shared Makefile:

```make
NAME = my-cpp-app
NAVY_RUNTIME = cxx
SRCS = main.cpp
include $(NAVY_HOME)/Makefile
```

Then build from the repository root:

```bash
source scripts/setup-env.sh
make -C navy-apps/apps/my-cpp-app ISA=riscv64
```

For an existing compatible application, `NAVY_RUNTIME=cxx` can also be passed
to make. When using a custom generated build location, export
`NAVY_CXX_SYSROOT` pointing to its `sysroot/riscv64-unknown-elf` directory for
application builds. `check-navy-cxx.sh` handles this automatically.

Objects, archives and executables have separate `riscv64-cxx` names. Navy
rebuilds its OS and application-library adapters against this profile's
headers. Do not add the legacy `libc` or `compiler-rt` to its dependencies;
the build rejects those combinations. The final link uses explicit matching
archive paths rather than the installed compiler's default multilib.

## Runtime ownership

Navy retains process entry, argument/environment setup and its Nanos syscall
convention. Newlib owns allocation, C streams and exit registration;
libstdc++/libsupc++ owns C++ allocation, guards, RTTI and exception machinery;
libgcc supplies arithmetic helpers and stack unwinding. The Navy OS and
filesystem adapter archives are resolved before Newlib's optional fallbacks.

GCC's matching CRT registers unwind frames through `.preinit_array`, before
even priority global constructors. Navy registers Newlib's finalisation arrays
and enters its normal `exit` path after `main`. Both Newlib exit-registration
and exit-traversal objects explicitly enable dynamic callback blocks; this
avoids the default 32-callback limit without disabling Newlib's allocator.

All runtime C and C++ frames are built with unwind metadata. Keep that metadata
when adding libraries, particularly C callbacks that may propagate C++
exceptions. See GCC's [exception code-generation options](https://gcc.gnu.org/onlinedocs/gcc/Code-Gen-Options.html)
and [libstdc++ configuration options](https://gcc.gnu.org/onlinedocs/libstdc++/manual/configure.html).
Newlib hardware-misaligned access is explicitly disabled because NEMU traps
unaligned memory accesses even when a compiler classifies them as merely slow.

## Regression coverage and current limits

The programme in `navy-apps/tests/cpp-runtime-test` checks:

- Vector growth and sorting, strings, unique/shared/weak ownership and globals.
- Over-aligned allocation, throwing/nothrow allocation failure, and local-static
  initialisation that throws once and succeeds on retry.
- Exceptions across separately compiled functions, the expected destructor
  order, RTTI, and unwinding through a Newlib C `qsort` callback.
- Integer/floating `to_chars`, `std::format`, software maths and console streams.
- File streams, directory creation/iteration, rename and removal, and ordinary
  error reporting for an unsupported permission operation.
- Priority-constructor exceptions, 96 exit callbacks and global destruction.

Only RV64 is supported by this profile. Threads and TLS require a separate
kernel/runtime design; the single-thread library configuration does not provide
concurrency. Dynamic linking is not supported. Locale support is generic.
Filesystem services follow the existing Nanos implementation: the working
directory remains the root, and permission changes, links and entropy queries
report `ENOSYS`. Other library facilities needing missing OS services may need
additional adapters; merely having a standard header does not establish that
every operation is supported.
