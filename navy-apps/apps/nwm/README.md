# NWM

NWM runs as a user process. Each application has its own process and private
memory, while its canvas is a memory-backed file shared with the manager.
Nanos-lite supplies the process, pipe and mapping operations through Navy's
`libos`; native builds use the host operating system.

## Building and starting

Build the manager through the normal Navy application rule:

```sh
make -C navy-apps/apps/nwm ISA=riscv32
```

The guest ISA names are `riscv32`, `riscv64`, `x86` and `mips32`. The matching
Nanos-lite architectures add the `-nemu` suffix. Build every client for the same
ISA as the manager and include the clients in the filesystem image. NWM also
needs `share/fonts/Courier-7.bdf` and `share/fonts/Courier-8.bdf` in that image.

For Nanos image selection and the four-ISA verification command, see the
[Nanos-lite NWM guide](../../../nanos-lite/NWM.md).

NWM accepts application paths as optional startup arguments:

```text
/bin/nwm /bin/nterm /bin/nslider
```

Without arguments, use the application finder to launch an installed app from
NWM's catalogue. On Nanos/NEMU, left-click an icon; keyboard selection with
Left/Right and Return works on both Nanos/NEMU and native Navy.
Alt+R opens the finder again. Alt+Grave changes the focused window and Alt+Arrow
moves it. The default Nanos image includes only Terminal from the catalogue.

The original course controls are keyboard based, as described in `notes/4.5.html`
at the repository root. Mouse activation is an additional shortcut in this port.

## Client communication

The child inherits three descriptors across `execve`:

| Descriptor | Purpose |
| --- | --- |
| 3 | Events and the initial canvas acknowledgement from NWM |
| 4 | A canvas-size request sent to NWM; closed after the acknowledgement |
| 5 | The shared canvas file, mapped by both NDL and NWM |

A normal request is `WIDTH HEIGHT`; NWM replies `mmap ok` when the canvas is
ready. The request `0 0` asks NWM to choose the largest client area that fits the
display after reserving its title bar and borders. In that case the reply is
`mmap ok WIDTH HEIGHT`. Both acknowledgements end with a newline, as do keyboard
events. NDL buffers the pipe stream and returns one complete event at a time,
retaining partial records and any events read alongside the acknowledgement.
NDL returns the chosen dimensions to the application. It then maps fd 5 and
copies pixels directly into the shared canvas. These user-space copies can be
pre-empted by timer interrupts, so a full-screen redraw does not hold the kernel
while the manager waits to run. NDL releases its mapping on shutdown.

The manager closes its copies of the child's pipe ends after `fork`, and the
child keeps only the descriptors it needs across `execve`. This lets pipe EOF
represent an actual disconnection. The manager reaps exited children with
`waitpid` and releases their windows and shared mappings.

The guest mapping API supports readable or readable/writable `MAP_SHARED`
memory-backed files and private anonymous mappings. Unsupported protection or
mapping flags fail explicitly; this is not a complete POSIX virtual-memory API.

## Regression checks

`tests/nwm-ipc-test` checks process isolation, shared canvases, blocking and
nonblocking pipes, descriptor duplication, close-on-exec, mapping lifetime and
child exit status. Install it as `/bin/nwm-ipc-test` before running it because
the test executes a fresh copy of itself.

The manager also has a bounded integration check:

```text
/bin/nwm --smoke-test /bin/nwm-client-test
```

Build and install `tests/nwm-client-test` with the manager. This mode starts two
clients, checks every pixel in each shared canvas and a visible pixel in the
composited result, and acknowledges the result through the event pipe. The
clients then exit. The manager reports `NWM_SMOKE_TEST: PASS` only after both
canvases were checked and both children exited successfully. A missing reply,
failed child or timeout produces a nonzero exit status.

`tests/nwm-launcher-test` uses the actual manager to open NTerm through a left
click and through Return. It checks the negotiated canvas, sends `selftest` and
`exit` through the keyboard event pipe, and requires both terminals to exit
successfully. The runner checks for two `NTERM_SELFTEST: PASS` messages.

The host finder check covers installed-app filtering, catalogue ordering, empty
images and click boundaries. Run it from the repository root:

```bash
mkdir -p .cache
c++ -std=c++11 -Wall -Wextra -Werror \
  -I navy-apps/apps/nwm/include -I navy-apps/libs/libbdf/include \
  navy-apps/tests/nwm-appfinder-test.cpp -o .cache/nwm-appfinder-test
.cache/nwm-appfinder-test
```

The host test `tests/ndl-nwm-routing-test.c`, linked with `libs/libndl/NDL.c`,
checks event routing on descriptor 3, the shared mapping of descriptor 5,
subrectangle and full-frame pixels, mapping cleanup, and both explicit and
negotiated sizes.
