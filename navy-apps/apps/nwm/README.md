# NWM

NWM is the window manager for Navy. Each application runs in its own process and
shares a canvas with the manager. The default Nanos-lite desktop includes Terminal,
FCEUX and [NavyMusicPlayer](../NavyMusicPlayer/README.md).

## Building and starting

Follow the [desktop quick start](../../../README.md#start-the-desktop) to boot NWM.
The [Nanos-lite guide](../../../nanos-lite/NWM.md) explains how to choose an ISA,
change the installed applications and test the kernel services.

Click an icon on NEMU, or use **←** and **→** to select an application and **Enter** to open it.

| Shortcut | Action |
| --- | --- |
| Alt+R | Reopen the launcher |
| Alt+Grave | Switch windows |
| Alt+Arrow | Move the focused window |

The launcher shows installed applications from its [catalogue](include/winimpl.h).
Build clients for the same ISA as NWM and keep `Courier-7.bdf` and `Courier-8.bdf`
in `/share/fonts/`. You can also pass application paths at startup, e.g. `/bin/nwm /bin/nterm`.

## Client communication

Use [NDL](../../libs/libndl/include/NDL.h) to open a window. `NDL_GetDisplaySize`
reads the display limits from `NWM_DISPLAY_SIZE`. Call `NDL_OpenCanvas(&w, &h)`
with both dimensions set to zero to request the largest canvas that fits.
The function returns the actual dimensions through `w` and `h`.

| File descriptor | Purpose |
| --- | --- |
| 3 | Canvas acknowledgement followed by newline-delimited input events |
| 4 | Canvas size request, closed after acknowledgement |
| 5 | Shared pixel buffer, mapped by NWM and the client |

For a `WIDTH HEIGHT` request the reply is `mmap ok`. A `0 0` request receives
`mmap ok WIDTH HEIGHT`. NDL retains any input that arrives with the reply.
NWM redraws changed parts of the shared canvas and releases the mapping when the client exits.

### Mouse and cursor

By default, clients receive keyboard events. Pass `NDL_INIT_NWM_MOUSE` to `NDL_Init`
or `SDL_Init` to request `mouse cursor`. Use `NDL_PollEvent()` to read keyboard and
[mouse events](../../../guide/devices.md#keyboard-and-mouse) in order.
Mouse coordinates are relative to the focused canvas.

A `cursor` suffix in the reply adds a `uint32_t` after the pixels on descriptor 5.
`NDL_SetCursor` writes the requested shape there. With a mouse-only reply, events
still work and changing the cursor fails with `ENOTTY`.

A left drag keeps receiving events outside the window, with coordinates clamped
to its edge. Commit the drag on release. Cancel it on motion without the left
button held, including the `mm 0 0 0` sent when focus changes. A full event pipe
can drop input, so clients should drain it regularly.

## Regression checks

Run `bash tools/check-nwm-nanos.sh riscv64` from the repository root to check IPC,
shared canvases and the terminal launcher. Omit `riscv64` to test all four guest ISAs.

<details>
<summary>Check the launcher and compositor on the host without NEMU</summary>

```bash
mkdir -p .cache
c++ -std=c++11 -Wall -Wextra -Werror \
  -I navy-apps/apps/nwm/include -I navy-apps/libs/libbdf/include \
  navy-apps/tests/nwm-appfinder-test.cpp -o .cache/nwm-appfinder-test
.cache/nwm-appfinder-test
c++ -std=c++17 -I navy-apps/apps/nwm/include -I navy-apps/libs/libbdf/include \
  -I navy-apps/libs/libndl/include -I navy-apps/libs/libos/include \
  navy-apps/tests/nwm-redraw-test.cpp \
  navy-apps/apps/nwm/src/{wm,events,window}.cpp -Wl,--wrap=open -o .cache/nwm-redraw-test
.cache/nwm-redraw-test
```

</details>
