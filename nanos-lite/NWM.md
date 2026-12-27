# Running NWM on Nanos-lite

NWM is an optional boot workload. The manager and each application have separate
processes and private memory. They exchange input and control messages through
pipes and share the physical pages containing each window's canvas.

## Build and run

From the repository root, initialise the build environment:

```bash
source scripts/setup-env.sh
```

Select a NEMU configuration matching the guest ISA, then build and start NWM.
For example, an RV64 session with a visible display uses:

```bash
make -C nemu riscv64-am-sdl_defconfig
make -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b update run
```

Use `riscv32-nemu`, `riscv64-nemu`, `x86-nemu` or `mips32-nemu` for `ARCH`.
The NEMU configuration must select the corresponding ISA, 128 MiB of memory
and the display/input devices. Headless configurations disable the visible
window; enable the VGA screen in `make -C nemu menuconfig` for interaction.

The default NWM image includes Terminal, FCEUX and the
[SC-55 MIDI player](../navy-apps/apps/nmidi/README.md). Click an icon to launch
it, or use Left/Right and Return. For SC-55 playback, configure the NEMU backend
and copy your MIDI files into `navy-apps/fsimg/share/music/` before `update`.
In FCEUX, use Up/Down and Return to start a ROM.
Copy `.nes` files to `fceux-am/nes/rom/` before running `update`.
Alt+R opens the finder again. Alt+Grave changes focus and Alt+Arrow moves a
window. The finder shows installed applications from NWM's catalogue; additional
applications still need their own matching-ISA executable and data. For example:

```bash
make -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm \
  NAVY_APPS="nwm nterm nslider" NAVY_TESTS="" FS_MODE=fat32 NEMUFLAGS=-b update run
```

`update` replaces the installed Navy filesystem image with the selected apps.
Use `NANOS_INIT=games` to select the games boot workload again.

## Supported services and limits

| Service | Behaviour |
| --- | --- |
| `fork` | Copies private user pages; retains shared canvas pages; returns a distinct child PID |
| `execve` | Replaces the calling image and closes descriptors marked close-on-exec |
| `exit`, `waitpid` | Terminates and reaps children; supports waiting for a PID or any child and `WNOHANG` |
| `pipe`, `pipe2` | Blocking or non-blocking byte streams, EOF, `EAGAIN` and `EPIPE`; writes up to 4 KiB are atomic |
| `dup`, `dup2`, `fcntl` | Shared file offsets/status flags; separate close-on-exec flags per descriptor |
| `memfd_create`, `ftruncate` | Page-backed memory files; growth keeps existing page addresses stable |
| `mmap`, `munmap` | Shared memory-file mappings and private anonymous mappings; readable or readable/writable access |

Unsupported mapping flags and protection combinations return an error. Memory
files cannot shrink while mapped: `ftruncate` returns `EBUSY`. Unmap first, then
resize. Partial unmapping is supported for regions created by `mmap`.

There are 128 descriptors per process, 512 shared open descriptions, 64 pipes,
64 memory files and 64 mapping records per process. The process table reserves
the original four workload slots and allows 16 forked children. Mapping allocation
and fork fail when their resource bounds are reached. This is the NWM service set,
not a complete POSIX kernel: general signals, process groups in `waitpid`,
arbitrary disk-file mappings and executable/protection-changing mmap are absent.

Only the selected application's process group and the optional background slot
are scheduled. NWM's children inherit its group, so they run alongside the
manager. Other games remain dormant until selected in games mode.

## Verification

The end-to-end check builds and boots the IPC, two-window canvas and real-terminal
launcher tests sequentially on all four ISAs:

```bash
bash tools/check-nwm-nanos.sh
```

Pass ISA names to run a subset, for example:

```bash
bash tools/check-nwm-nanos.sh x86 mips32
```

The check uses a temporary filesystem image, retains its logs and restores the
previous NEMU configuration and corresponding build. It uses interpreter
execution to test the shared OS behaviour. The IPC test covers fork isolation,
descriptor inheritance, shared-memory lifetime, pipe behaviour, partial unmap
and repeated allocation totalling more than guest RAM. The NWM smoke test checks
both clients' canvas pixels, a composited pixel, and successful child exits.
The launcher test opens real NTerm through a click and through Return, checks its
negotiated canvas, types `selftest` and `exit`, and verifies both child exits.
Mouse input is injected at NWM's event handler in this headless check.

Focused host checks are available separately:

```bash
make -C nanos-lite/tests/fat32 test
make -C nanos-lite/tests/fs-ipc test
make -C nanos-lite/tests/mm test
```

See the Navy NWM README for the client descriptor protocol and the NDL routing
regression.
