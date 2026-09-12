# Guest toolchain check

Run from the repository root:

```bash
bash tools/check-guest-toolchain.sh
bash tools/check-nwm-nanos.sh
```

The first command boots the probe on RV64 and RV32. Optional arguments select
`riscv64`, `riscv32`, `x86` or `mips32`. The second command checks NWM IPC, drawing
and launcher responsiveness on all four ISAs. Both commands use private disk
images, retain their logs and restore the previous NEMU configuration.

The probe checks GNU17, two C++23 language features (`if consteval` and multiple
subscript arguments), C/C++ linkage, 64-bit integer division, a global
constructor and a local destructor. On RISC-V it also rejects a compiler that
defines `__linux__`. Success requires both `TOOLCHAIN_TEST: PASS` and a good
NEMU trap. It does not establish complete C++23 standard-library support.

The separate [optional RV64 C++ runtime](../../runtime/cxx/README.md) adds a
matching standard-library stack, exceptions and RTTI. Its runtime milestones
are checked with `bash tools/check-navy-cxx.sh`.

## Migration boundaries

The RISC-V guest default is `riscv64-unknown-elf-`. GNU17 and C++23 are explicit
in the shared AM/Navy rules. Startup, syscall handling and the bundled
libc/libos/compiler-rt remain in use. Target ISA and soft-float ABI flags are
unchanged; the compiler's default libraries are not automatically linked.

The pinned generated Newlib needs internal syscall declarations enabled with
`_COMPILING_NEWLIB` and its own private POSIX include directory. POSIX/BSD
feature visibility is explicit for Navy clients because the bare-metal C++
driver does not supply Linux's feature macros.

Newer GCC diagnoses calls that the old compiler accepted without declarations.
The parent build now disables optional Newlib code whose backends Navy does not
provide: `getpass`, `posix_spawn`, the separate `stat64` ABI, and `wcstold` where
long-double conversion is unavailable. MIPS keeps its existing conversion path
where `long double` equals `double`. These were not working APIs before the
migration; no placeholder implementations or Linux platform macros are added.
The pinned generated Newlib checkout remains unmodified.

Compiler identities, source lists and flags are recorded in each object
directory. A compiler or dialect change, including switching back, invalidates
the corresponding objects. Archives are recreated to discard removed sources.

An explicit compiler override remains available for comparison, for example:

```bash
source scripts/setup-env.sh
make -C navy-apps/tests/hello ISA=riscv64 CROSS_COMPILE=riscv64-linux-gnu-
make -C navy-apps/tests/hello ISA=riscv64
```

The dedicated probe intentionally rejects the Linux override. Native NEMU
keeps its host compiler; x86, MIPS and LoongArch keep their existing compiler
prefixes. The special minirv pipeline keeps its existing Linux tools and custom
assembly transformation wrappers.

## Verified migration

The migration was tested with RISC-V GCC 16.1.0 and binutils 2.46. All four
probe boots and all twelve NWM workloads passed on RV64, RV32, x86 and MIPS32.
The latter two retain their existing toolchains. These are execution checks;
they do not establish complete C++23 or standard-library conformance.

Additional checks passed: RV32E probe compilation/linking; RV64 Doom,
ONScripter and FCEUX builds; native libos with C++23; software maths and the
filesystem/ABI suite. The game builds and RV32E check do not include execution.
Compiler and dialect overrides rebuilt objects on both the outward and return
switches, an unchanged build kept its object timestamps, and reducing an AM
archive's source list removed its obsolete members before restoring the full
library.
