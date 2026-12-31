# NWM

**NWM is no longer maintained.** Nanos-lite has removed its dedicated desktop
boot mode and window management support. The source and client protocol remain
available for historical reference.

NWM ran each application in a separate process and shared a canvas with it.
The [launcher catalogue](include/winimpl.h) included [NTerm](../nterm/README.md).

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
