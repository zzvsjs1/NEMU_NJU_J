# Running NWM on Nanos-lite

NWM is an optional boot workload. The manager and each application have separate
processes and private memory. They exchange input and control messages through
pipes and share the physical pages containing each window's canvas.

## Build and run

From the repository root, initialise the build environment and create the
directory used by FCEUX. It can be empty.

```bash
source scripts/setup-env.sh
mkdir -p fceux-am/nes/rom
```

Before building the image, put any `.nes` files in `fceux-am/nes/rom/` and music in
`navy-apps/fsimg/share/music/`. Only MIDI needs the [SC-55 setup](../navy-apps/apps/NavyMusicPlayer/README.md#run-on-nemu).

The RV64 preset below replaces `nemu/.config`. [Back up guest data](../navy-apps/README.md#file-system-image)
before running `update`. Use `-j1` so the image is ready before NWM starts.

```bash
make -C nemu riscv64-am-sdl_defconfig
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b update run
```

Use `riscv32-nemu`, `riscv32e-nemu` or `riscv64-nemu` for `ARCH`.
The NEMU configuration must select the matching ISA, 128 MiB of memory
and the display and input devices. For RV32E+A, start with
`make -C nemu riscv32e-nanos-headless_defconfig`. In
`make -C nemu menuconfig`, enable the VGA screen for interaction and
disable dummy audio for audible playback. Plain RV32E is for bare-metal
applications. Guest x86 and MIPS32 ports are future work.

The default NWM image includes Terminal, FCEUX and
[NavyMusicPlayer](../navy-apps/apps/NavyMusicPlayer/README.md). Click an icon or
use Left/Right and Return. In FCEUX, use Up/Down and Return to start a ROM.
Alt+R reopens the launcher. Alt+Grave changes focus and Alt+Arrow moves a window.

The launcher shows installed applications from [NWM's catalogue](../navy-apps/apps/nwm/include/winimpl.h).
To build a smaller image with just the terminal and the music player, use

```bash
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm \
  NAVY_APPS="nwm nterm NavyMusicPlayer" NAVY_TESTS="" FS_MODE=fat32 NEMUFLAGS=-b update run
```

To switch back to the five games, back up the guest disk and rebuild it with
`NANOS_INIT=games` and `update`. Changing the boot setting alone leaves the
previous applications on the disk. For another boot of the same image,
omit `update`.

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
64 memory files and 64 mapping records per process. Thread stacks and TLS
reservations share that mapping budget. NWM occupies slot zero of 20 process
slots, leaving up to 19 children. A child awaiting `waitpid` still holds its
slot. The system supports 64 thread slots across all applications. Memory or
other resource limits may be reached earlier. General signals, process groups
in `waitpid`, arbitrary disk-file mappings and changing mapping protections
are unsupported.

## Window focus and CPU time

NWM owns the physical display and input queue. It forwards events to a window
over a pipe and composites its canvas. Every runnable application receives
[CPU time](THREADS.md). The focused application has weight four, and each
other application and the manager have weight one. When the manager takes
focus its own weight becomes four. Only the focused group's PCM reaches the
host output.

Only the manager may use the [application group calls](../navy-apps/libs/libos/include/navy/app.h).
`navy_spawn_group()` forks a client into its own group before it becomes
runnable. Ordinary forks inherit their group. `navy_focus_group(pid)` selects
the group by its launch PID, and zero returns focus to the manager. A group's
identity remains valid until its final member exits. NWM checks
`navy_group_alive(pid)` before closing the window and reaps adopted children
even if their launcher has already exited.

## Verification

The end-to-end check builds and boots the audio, IPC, two-window canvas
and real-terminal launcher tests on RV32, RV32E+A and RV64.

```bash
bash tools/check-nwm-nanos.sh
```

Pass ISA names to run a subset.

```bash
bash tools/check-nwm-nanos.sh riscv32 riscv64
```

The check builds NEMU and the guest in a private directory. It removes
that directory on exit. Set `KEEP_TEST_ARTIFACTS=1` to keep the logs and
temporary filesystem image. It uses interpreter
execution to test the shared OS behaviour. The IPC test covers fork isolation,
descriptor inheritance, shared-memory lifetime, pipe behaviour, partial unmap
and repeated allocation totalling more than guest RAM. The NWM smoke test checks
both clients' canvas pixels, a composited pixel, and successful child exits.
The launcher test opens real NTerm through a click and through Return, checks its
negotiated canvas, types `selftest` and `exit`, and verifies both child exits.
The launcher also hands one canvas and input pipe down through 24 generations
of children to check that the window stays open and process slots are reused.
Mouse input is injected at NWM's event handler in this headless check.

Run the focused host checks separately with the following commands.

```bash
make -C nanos-lite/tests/fat32 test
make -C nanos-lite/tests/fs-ipc test
make -C nanos-lite/tests/mm test
```

See the [Navy NWM guide](../navy-apps/apps/nwm/README.md#client-communication)
for the client protocol.
