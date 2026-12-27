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
moves it. The default Nanos NWM image includes Terminal, FCEUX and the
[SC-55 MIDI player](../nmidi/README.md).

The original course controls are keyboard based, as described in `notes/4.5.html`
at the repository root. Mouse activation is an additional shortcut in this port.

## Client communication

NWM owns the physical `/dev/framebuffer` and passes `NWM_DISPLAY_SIZE=WIDTHxHEIGHT`
to each client in its environment. A client can call `NDL_GetDisplaySize(&w, &h)`
to query these limits without opening the device. `NDL_OpenCanvas(&w, &h)`
negotiates the actual canvas size with NWM.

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

On each render tick, NWM compares each shared row with its local copy. It
copies the span between the first and last changed pixel and marks the
intersecting 16×16 screen tiles. Moving a window or changing the stacking
order invalidates the affected window bounds. Unchanged canvases require
no framebuffer writes. This works with the existing shared memory protocol.

Mouse forwarding is opt-in. Passing `NDL_INIT_NWM_MOUSE` to `NDL_Init` or
`SDL_Init` appends ` mouse cursor` to the size request, for example
`0 0 mouse cursor`. Only NMidi requests this in the default image.
Older managers recognise the first option and keep their normal pixel-only
mapping. NWM still accepts `WIDTH HEIGHT mouse` for clients that only want
events.

The focused client receives button, motion and wheel records on fd 3 in
`/dev/mouse` format, relative to its canvas. Use `NDL_PollEvent` to consume
keyboard and mouse records in order. A device-specific poll leaves the
other type pending.
Clients using the original request keep keyboard-only input.
Input writes are nonblocking. If the client fills its event pipe, NWM drops
the current record and resumes delivery once the client makes room.

When NWM replies `mmap ok WIDTH HEIGHT cursor`, fd 5 has one additional
`uint32_t` immediately after the pixels. `NDL_SetCursor(shape)` writes a
`FRAMEBUFFER_CURSOR_*` value from `<sys/framebuffer.h>` to this word.
NWM checks the focused client's request on each render tick and applies it
to the host pointer while it is over the canvas or captured by a left drag.
The optional word is excluded from redraws. If the manager acknowledges
only the pixels, mouse input remains available and `NDL_SetCursor` returns
`-1` with `errno` set to `ENOTTY`.

For cursor-aware clients a left press inside the canvas captures motion
and release, with out-of-bounds coordinates clamped to the nearest edge.
Other presses and wheel events outside the canvas are ignored. Leaving
without a drag sends a single `mm 0 0 0` record to clear hover. Changing
focus, moving the window or opening the finder or switcher also sends
this record to cancel any drag. Clients should cancel a drag on motion
without the left button held and commit it only on a left release.

For a focused client with cursor support, NWM forwards up to 32 input
records per turn. It also yields when the input pipe is idle so that the
client can finish longer operations such as a seek. NMidi yields back
after servicing audio and updating the canvas. NWM checks for the input
response at up to 60 Hz, then returns to its usual 30 Hz interval.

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
successfully. It also checks mouse opt-in, client coordinates, dragging
across window edges, a cursor word on a separate page and recovery after
a full event pipe. The runner checks for two `NTERM_SELFTEST: PASS` messages.

The host finder check covers installed-app filtering, catalogue ordering, empty
images and click boundaries. Run it from the repository root:

```bash
mkdir -p .cache
c++ -std=c++11 -Wall -Wextra -Werror \
  -I navy-apps/apps/nwm/include -I navy-apps/libs/libbdf/include \
  navy-apps/tests/nwm-appfinder-test.cpp -o .cache/nwm-appfinder-test
.cache/nwm-appfinder-test
```

The compositor test checks idle and partial updates, cursor negotiation,
pointer capture, overlap, off-screen movement, switching windows and restoring
the launcher after the last client closes. It uses an in-memory display and
needs no running NEMU instance.

```bash
mkdir -p .cache
c++ -std=c++17 -I navy-apps/apps/nwm/include -I navy-apps/libs/libbdf/include \
  -I navy-apps/libs/libndl/include -I navy-apps/libs/libos/include \
  navy-apps/tests/nwm-redraw-test.cpp \
  navy-apps/apps/nwm/src/{wm,events,window}.cpp -Wl,--wrap=open -o .cache/nwm-redraw-test
.cache/nwm-redraw-test
```

The host test `tests/ndl-nwm-routing-test.c`, linked with `libs/libndl/NDL.c`,
checks event routing on descriptor 3, the shared mapping of descriptor 5,
subrectangle and full-frame pixels, mapping cleanup, explicit and negotiated
sizes, older manager replies and standalone cursor changes.
