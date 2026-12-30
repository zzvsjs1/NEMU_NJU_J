# Guest toolchain check

The guest check uses ripgrep (`rg`). Run the two checks in sequence from
the repository root because they share `nemu/.config` and build outputs.

```bash
bash tools/check-guest-toolchain.sh
bash tools/check-nwm-nanos.sh
```

Both commands cover RV64, RV32 and RV32E+A. Pass `riscv64`, `riscv32` or
`riscv32e` to select one target. The first command boots the language probe.
The second checks audio, NWM IPC, drawing and launcher responsiveness.
Both use private disk images, retain their logs and restore the previous NEMU
configuration. The x86 and MIPS32 guest ports are future work.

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
libc/libos/compiler-rt remain in use. Navy's RISC-V targets now include the
A extension and retain the soft-float ABI. The `riscv32e` probe runs on the
Nanos RV32E+A preset. The plain RV32E bare-metal preset still omits A.
The linker uses the libraries specified by Navy.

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

## Original compiler migration

The earlier migration predates the unified pthread runtime. It used RISC-V
GCC 16.1.0 and binutils 2.46. Its results for RV64, RV32, x86 and MIPS32
apply only to that version.

That migration also checked RV32E compilation and linking, RV64 Doom,
ONScripter and FCEUX builds, native libos with C++23, software maths and the
filesystem/ABI suite. To include RV32E execution with the current runtime, run
`bash tools/check-guest-toolchain.sh riscv32e`.
Compiler and dialect overrides rebuilt objects on both the outward and return
switches, an unchanged build kept its object timestamps, and reducing an AM
archive's source list removed its obsolete members before restoring the full
library.
