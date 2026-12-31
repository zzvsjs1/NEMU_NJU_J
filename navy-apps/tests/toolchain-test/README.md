# RISC-V guest toolchain

Install **GCC 16.1.0** for `riscv64-unknown-elf`, including G++, binutils
and the compiler headers. Put its `bin` directory on `PATH` or set
`CROSS_COMPILE` to the absolute tool prefix. One compiler builds RV32,
RV32E and RV64. The Linux host also needs GNU Make, GCC, G++, Git,
curl, xz, tar, gawk, Flex, Bison, flock, and the GMP, MPFR and MPC
development packages. The tests use rsync, ripgrep, Python 3 and the
[normal NEMU build dependencies](../../../README.md#quick-start).

From the repository root, build a single application with

```bash
source scripts/setup-env.sh
JOBS=8 make -j8 -C navy-apps/tests/hello ISA=riscv64 app
```

## Runtime sources and cache

The [version pins](../../scripts/runtime/versions.mk) select both sources.
No neighbouring toolchain checkout or configured GCC build is required.

- [newlib-navy](https://github.com/zzvsjs1/newlib-navy) contains the
  Newlib 4.6.0 release under `upstream/`. Navy clones it into `libs/libc`
  and automatically migrates the previous clean, detached checkout.
  A different branch or tracked edits must be resolved by the developer.
- [GNU GCC 16.1.0](https://ftp.gnu.org/gnu/gcc/gcc-16.1.0/gcc-16.1.0.tar.xz)
  supplies libgcc and the optional C++ libraries for all three ABIs. The first build
  downloads about 98 MiB, verifies SHA-256 and generates target headers
  and `libgcc.mvars`. It uses the installed cross compiler to compile the
  libraries. The installed compiler and its multilibs stay unchanged.

`navy-apps/runtime/build/gcc-16.1.0/` holds the archive, extracted sources
and generated GCC headers. This cache can be removed between builds.
The next runtime rebuild will download and prepare GCC again. Navy keeps
installed C sysroots under `runtime/build/<ISA>/sysroot/riscv64-unknown-elf`
and removes intermediate library builds on success. Each ABI has its own
build lock, manifest and logs. A matching installation works offline.

Navy configures Newlib and libm for local-exec TLS, retargetable locks,
64-bit time and software floating point. Libos owns startup, syscalls
and pthread operations. The [C++ profile](../../runtime/cxx/README.md)
also builds the C libraries with unwind information for exceptions.
Both profiles use libgcc built for the requested ISA and ABI. RISC-V NEMU
AM kernels include A and use a separate freestanding runtime without TLS.
The x86 and MIPS32 Navy guest ports remain future work.

Navy compiles RISC-V applications and libraries with separate sections for
functions and data. The linker loads the entire libos archive before Newlib
to resolve platform overrides, then `--gc-sections` removes unreferenced
sections from the executable. A single-threaded application can use Newlib's
locks without carrying `pthread_create`. To compare loadable sizes, sum
`FileSiz` for the `LOAD` segments in `readelf -lW` output. The ELF file can
also contain substantial debug information, especially in the C++ profile.

## Checks

```bash
bash tools/check-guest-toolchain.sh
bash tools/check-nanos-ipc.sh
bash tools/check-navy-cxx.sh
```

The first two runners cover RV64, RV32 and RV32E. Pass `riscv64`,
`riscv32` or `riscv32e` to select one. The runners use private NEMU
configurations, object directories and disk images. They remove temporary
files on exit, including after failures. Set `KEEP_TEST_ARTIFACTS=1` to
retain the private tree and logs for diagnosis.

The toolchain probe checks GNU17 and C++23 language features, linkage,
integer division, constructors and destructors, the Newlib version,
64-bit time, password lookup and libm numerical results. The RV32 run
also checks the linked symbols, ELF attributes and disassembly for soft
float. Run just that check with `bash tools/check-libc-soft-math.sh`.
Success requires a programme marker and a good NEMU trap.

The IPC runner checks audio, process creation, pipes and shared memory.
The C++ runner validates the libraries and exercises exceptions, RTTI,
standard library facilities and threads. It defaults to RV64. Pass
`riscv32` or `riscv32e` to check the corresponding 32-bit runtime.
