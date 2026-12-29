# Devices in NEMU and Navy

[Project](../README.md) · [简体中文](devices.zh-CN.md)

NEMU emulates the hardware. Abstract Machine (AM) reads and writes its registers.
Nanos-lite exposes devices as files to Navy programs. On Linux, Navy's
[native adapter](../navy-apps/libs/libos/src/native.cpp) provides the same
interfaces for input, graphics and PCM audio.

For most applications, use [NDL](../navy-apps/libs/libndl/include/NDL.h).
For direct device access, include `<sys/ioctl.h>` and the device header linked below.

## Keyboard and mouse

`/dev/keyboard` and `/dev/mouse` are independent read-only queues.
A 64-byte buffer fits one newline-terminated event. A read returns zero bytes when idle.
`NDL_PollKeyboard()` and `NDL_PollMouse()` leave the other queue alone.
`NDL_PollEvent()` checks both, alternating which one it tries first in standalone mode.

| Record | Meaning |
| --- | --- |
| `kd RETURN`, `ku A` | Press Enter, release A |
| `mm X Y BUTTONS` | Move the pointer |
| `md BUTTON X Y BUTTONS` | Press a button |
| `mu BUTTON X Y BUTTONS` | Release a button |
| `mw DX DY X Y BUTTONS` | Scroll by the given wheel deltas |

`BUTTON` is `LEFT`, `MIDDLE` or `RIGHT`. Their mask values are 1, 2 and 4 respectively.
Coordinates refer to the framebuffer or, for [NWM mouse clients](../navy-apps/apps/nwm/README.md#mouse-and-cursor),
the client canvas. In games mode, Nanos-lite handles F1–F5 while reading the keyboard.
Keep polling even in mouse-driven applications.

Rebuild older NDL applications when changing device interfaces. Code that opened a combined
event file should use the two queues or `NDL_PollEvent()`.

## Display

Open `/dev/framebuffer` with `O_WRONLY | O_CLOEXEC`. See [framebuffer.h](../navy-apps/libs/libos/include/sys/framebuffer.h).

1. Call `ioctl(fd, FRAMEBUFFER_GET_INFO, &info)` with a `FramebufferInfo` to get the visible width and height.
2. Seek to `((off_t)y * info.width + x) * 4` before each write. Pixels are row-major `0x00RRGGBB`.
   Write partial-width rectangles one row at a time. Neither a query nor a write advances the offset.
3. Use `NDL_SetCursor(shape)` or `ioctl(fd, FRAMEBUFFER_SET_CURSOR, &shape)` with a `uint32_t`
   from `FRAMEBUFFER_CURSOR_*`. Restore the host cursor with `FRAMEBUFFER_CURSOR_DEFAULT`.

A non-empty write outside the visible area or with an offset or length misaligned to four bytes fails with `EINVAL`.
AM can copy rectangles using `AM_GPU_FBDRAW`. The display is 400×300 or 800×600.
Resizing or restoring the host window keeps the guest resolution and aspect ratio.
NEMU centres and redraws the last frame even if the application is idle.

## Sound

### PCM playback

Open `/dev/audio` with `O_RDWR | O_CLOEXEC`. Use the same descriptor for all three operations.
The [audio header](../navy-apps/libs/libos/include/sys/audio.h) defines `AudioConfig`.

| Call | Result |
| --- | --- |
| `ioctl(fd, AUDIO_SET_CONFIG, &cfg)` | Set `freq` in Hz, `channels` (1–8) and `samples` (1–65,535 frames per callback). Success clears the queue. |
| `read(fd, &free_bytes, sizeof(free_bytes))` | Read one `int32_t` giving the space available in bytes. |
| `write(fd, pcm, len)` | Queue signed 16-bit PCM in native byte order. The call blocks until all bytes are queued. |

AM copies samples into a ring buffer shared with the SDL audio callback.
Switching foreground applications can restore an application's audio format and discard queued sound.
For dropouts, set `NEMU_AUDIO_STATS=1` and inspect `underruns` during continuous playback.

### MIDI synthesis

Nanos-lite on NEMU exposes one device per synthesiser. See [setup](../navy-apps/apps/NavyMusicPlayer/README.md#run-on-nemu)
and [synth.h](../navy-apps/libs/libos/include/sys/synth.h). Existing SC-55 applications
can continue to use [sc55.h](../navy-apps/libs/libos/include/sys/sc55.h).

| Device | Model | Sample rate | MIDI inputs |
| --- | --- | --- | --- |
| `/dev/sc55` | SC-55 | 32,000 Hz by default, accepts 8,000 to `INT32_MAX` Hz | A |
| `/dev/sc88pro` | SC-88Pro | 32,000 Hz | A and B |
| `/dev/sd90` | SD-90 | 44,100 Hz | A and B |

1. Open the chosen path with `O_RDWR | O_CLOEXEC`. Different models can run concurrently.
   A second independent open of the same path fails with `EBUSY`.
2. Set the rate once with `ioctl(fd, SYNTH_SET_SAMPLE_RATE, &rate)`. The helpers
   `synth_model_path(model)` and `synth_model_rate(model)` return the path and preferred rate.
   Check for a zero return value. For `EIO`, check the backend and the model's ROMs.
3. Write MIDI bytes to A by default. On dual-input models, `ioctl(fd, SYNTH_SET_PORT, &port)`
   selects A (0) or B (1) for subsequent writes. Read signed 16-bit stereo PCM in multiples of four bytes.
4. Each device has its own clock. Reading PCM advances only that device, including both
   of its inputs. Render up to each event boundary before writing the next messages.
   `ioctl(fd, SYNTH_GET_PENDING, &count)` returns the pending byte count for that device.
   Older SC-55 drivers may return `ENOTTY` for this query.
5. All three ioctl arguments point to `uint32_t` values. Descriptors inherited through `fork()`
   or duplicated with `dup()` share a session and its selected port. Closing its last descriptor
   releases just that synthesiser. Reopen it to change the rate.

Both new models emulate the serial arrival of MIDI bytes. An event queued at frame
*N* starts transmission at that frame if the port is free. The first audible sample
also depends on the instrument and its attack. For long SysEx transfers, check the write count and make room by
rendering PCM before sending more data. A zero pending count means that the input
queues have drained. Firmware can still be processing a mode change.

Rebuild older Doom binaries that sent the sample rate in their first write, then refresh the image.
Doom mixes synthesised PCM with sound effects before sending it to `/dev/audio`.

## Clocks and serial output

Use the monotonic clock for elapsed time and the real-time clock for timestamps.
The RTC supplies a 64-bit uptime counter and Unix time in seconds and microseconds.
Nanos-lite exposes UTC through `time()`, `gettimeofday()` and `clock_gettime(CLOCK_REALTIME)`.
`CLOCK_MONOTONIC` uses uptime.

Navy's [libam](../navy-apps/libs/libam/src/ioe.c) converts `gettimeofday()` to a UTC calendar
date for `AM_TIMER_RTC` and Unix microseconds for `AM_TIMER_REALTIME`.
`AM_TIMER_UPTIME` reports time since NDL initialisation in microseconds, based on millisecond ticks.

Open `/dev/serial` for writing. No configuration is required. Nanos-lite directs stdout and stderr
to the serial port by default. Native Navy sends serial output to the host's stderr.

## Disk

NEMU first tries `$NAVY_HOME/build/ramdisk.img`, then `CONFIG_DISK_IMG_PATH`.
The controller transfers 512-byte blocks using guest physical memory. Reads past the end of
a partial final block return zeroes. Nanos-lite falls back to the embedded ramdisk if no
disk is available. See [building an image](../navy-apps/README.md#file-system-image).

If you only changed the music under `navy-apps/fsimg/share/music/`, close NEMU and
repack the existing FAT32 installation from the repository root. This keeps the
applications in `fsimg/bin/`. Files saved only inside the old image remain in
the numbered backup next to `ramdisk.img`.

```bash
(
  set -e
  cd navy-apps
  image=$(mktemp build/music.XXXXXXXX)
  trap 'rm -f -- "$image"' EXIT
  python3 scripts/mkfat32.py fsimg "$image"
  mv --backup=numbered "$image" build/ramdisk.img
)
```

Start the matching kernel again without `update`.

## SD card

With `FS_MODE=fat32`, Nanos-lite mounts a second image at `/sd` during boot on
RV32, RV64, x86 and MIPS32. **The card is read-only by default.** The system
disk keeps its usual write access.

### Configure the card in NEMU

From the repository root, open **Devices → Enable SD card controller** and keep
the default MMIO address.

```bash
source scripts/setup-env.sh
make -C nemu menuconfig
```

| Menu setting | Behaviour |
| --- | --- |
| Default SD card image path | Enter a literal absolute path. An empty path leaves the slot empty. |
| Allow SD card writes by default | Off by default. Enable it to save changes directly to the image. |
| Set a fixed SD card capacity | Off by default. NEMU detects the image length and the builder sizes new cards automatically. |
| SD card capacity in MiB | Appears when fixed capacity is enabled. Enter 64–32768, for example 8192 for 8 GiB. |

Save the configuration. For an existing image, skip creation. A fixed size
must match the image exactly, including when you override its path. NEMU
leaves the slot empty on a mismatch and never resizes a filesystem.

For a new card, run `make -C nemu sdcard-image` once. This creates an empty
FAT32 card at the configured path and refuses to overwrite an existing file.
To include initial files, supply a source directory when you create the card.

```bash
mkdir -p "$HOME/nemu-card"/{music,roms,documents}
make -C nemu sdcard-image SDCARD_SRC="$HOME/nemu-card"
```

Rebuild NEMU after changing menu settings. With the
[RV64 desktop](../README.md#start-the-desktop) installed, the usual launch
command builds the emulator and starts the guest with the saved settings.

```bash
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b run
```

### Override settings for one run

You can also build a card independently of menuconfig. **Running the standalone
builder again replaces the image, including any files saved by the guest.**

```bash
mkdir -p "$HOME/nemu-card"/{music,roms,documents}
python3 navy-apps/scripts/mkfat32.py --size 8G "$HOME/nemu-card" "$HOME/nemu-card.img"
```

`--size` sets the total capacity, including FAT32 metadata. Use whole binary
units from `64M` through `32G`, such as `1500MiB` or `4GiB`. Free space in the
image is sparse on supporting host filesystems. Omit `--size` for automatic
sizing with at least 64 MiB free.

To force read-only access, even on a writable build, set `NEMU_SDCARD_MODE=ro`.
In the guest, `/bin/NavyMusicPlayer /sd/music` opens the music folder.

```bash
NEMU_SDCARD="$HOME/nemu-card.img" NEMU_SDCARD_MODE=ro \
  make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b run
```

To save changes directly to the image, stop NEMU and start it with write access.
Reuse the same image on subsequent boots to keep the changes.

```bash
NEMU_SDCARD="$HOME/nemu-card.img" NEMU_SDCARD_MODE=rw \
  make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b run
```

- `NEMU_SDCARD` overrides `CONFIG_SDCARD_IMG_PATH` for both `sdcard-image` and NEMU. Use an absolute path because
  Make changes directories. Set `NEMU_SDCARD=""` for an empty slot.
- `NEMU_SDCARD_MODE` accepts `ro` or `rw`. Unset it to use the menu setting. Writers require an exclusive
  lock. Stop NEMU before editing the image on the host. An invalid mode, a lock
  conflict or an image already used as the system disk leaves the slot empty.
- The card hides any system entry named `/sd` while mounted. Close SD files or
  directories before removing or renaming them. Nanos-lite returns `EBUSY` for
  open entries. To move a file between volumes, copy it and delete the original
  after checking the copy. A cross-volume rename returns `EXDEV` in writable mode.
- Use a FAT32 volume starting at sector zero with 512-byte sectors. Nanos-lite
  skips partitioned or invalid images. FAT32 limits each file to 4 GiB minus
  one byte. Guest applications with signed 32-bit file offsets have a lower
  seek limit, even on a 32 GiB card.

## RISC-V memory map

The [AM platform header](../abstract-machine/am/src/platform/nemu/include/nemu.h) defines
the guest addresses. On x86, some devices use port I/O instead.

| Register or buffer | Address |
| --- | --- |
| RTC | `0xa0000048` |
| Keyboard | `0xa0000060` |
| Mouse | `0xa0000070` |
| VGA control | `0xa0000100` |
| Audio control | `0xa0000200` |
| SC-55 | `0xa0000240` |
| SC-88Pro | `0xa0000250` |
| SD-90 | `0xa0000260` |
| Disk | `0xa0000300` |
| Serial | `0xa00003f8` |
| Framebuffer | `0xa1000000` |
| Audio samples | `0xa1400000` |
| SD card controller | `0xa3000000` |

## Checks

Run from the repository root. SDL's dummy drivers avoid opening a window or speakers on the host.
In NEMU, `CONFIG_VGA_SHOW_SCREEN` controls the window and `CONFIG_AUDIO_DUMMY` discards queued audio.
For interactive use, enable the window and disable dummy audio.

```bash
source scripts/setup-env.sh
SDL_VIDEODRIVER=dummy make -C navy-apps/tests/framebuffer-test ISA=native run
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy make -C navy-apps/tests/audio-test ISA=native run
bash tools/check-input-devices.sh
bash tools/check-nemu-mouse-resize-axis.sh
make -C nemu/tests/sdcard test
for isa in riscv64 riscv32 x86 mips32; do bash tools/check-sdcard.sh "$isa"; done
```

For repeatable mouse input, set `NEMU_MOUSE_SCRIPT='move:42,17;down:left;wheel:-1,2;up:left'` before launching NEMU.
