# NMidi · SC-55 MIDI player

English · [简体中文](README.zh-CN.md)

NMidi is a graphical Navy application for browsing and playing MIDI files in the guest filesystem.
It sends MIDI events to `/dev/sc55` and plays the resulting stereo PCM through `/dev/audio`.
It shares the `libscore` parser with Doom and runs independently of Doom and its WAD files.

## Run an existing RV64 image

From the repository root, use the following command if you already have a matching NEMU binary,
Nanos-lite kernel and FAT32 image containing NMidi. It starts the existing build without rebuilding
the guest or changing the installed applications.

```bash
source scripts/setup-env.sh
unset NEMU_DISABLE_JIT
"$NEMU_HOME/build/riscv64-nemu-interpreter" -b \
  "$PWD/nanos-lite/build/nanos-lite-riscv64-nemu.bin"
```

The environment script sets `NAVY_HOME` so NEMU can open `navy-apps/build/ramdisk.img`.
The kernel determines what starts. A `NANOS_INIT=nmidi` build opens the player directly.
In a `NANOS_INIT=nwm` build, select **SC55 MIDI** in the launcher.

The executable keeps the name `riscv64-nemu-interpreter` in JIT builds.
Look for `jit: RISC-V64 native code arena` in the startup log to confirm that JIT is active.

## Set up or rebuild

Run these commands from the repository root in Bash. You need a matching RV64 toolchain,
a visible SDL display, mouse input and working audio output. Keep `CONFIG_AUDIO_DUMMY` disabled.

### Prepare the synthesiser

Run the first line in each new shell. If the SC-55 backend is missing, run the second line
**before building NEMU**, supplying the directory with your SC-55 v1.21 ROMs.

```bash
source scripts/setup-env.sh
bash scripts/setup-doom-sc55.sh --rom-dir /path/to/roms
```

The [setup script](../../../scripts/setup-doom-sc55.sh) fetches missing sources and verifies the ROMs.
NEMU reads them on the host from `navy-apps/apps/doom/game/sc55/`. With the backend already built,
you can set `NEMU_SC55_ROM_DIR` to another host ROM directory. The guest image needs no ROM files.

### Configure NEMU

Skip these commands if you already have a suitable configuration. Loading the SDL preset
replaces the current configuration and leaves JIT disabled.

```bash
make -C nemu riscv64-am-sdl_defconfig
make -C nemu menuconfig
```

On x86-64 hosts, enable **RISC-V64 execution acceleration → Enable RISC-V64 x86-64 JIT**
(`CONFIG_RV64_JIT=y`) in `menuconfig`. The environment script prints RV32 defaults.
The commands below select RV64 explicitly.

### Add music and build the guest

Extract any archives first. Copy your `.mid` and `.midi` files into
`navy-apps/fsimg/share/music/`, creating it if necessary. You can keep subfolders
and the original Chinese or Japanese names. Run `update` again after changing the files.

**Before running `update`**, back up any manual additions in the `bin/`, `share/games/`,
`share/slides/` and `tmp/` directories under `navy-apps/fsimg/`. Navy recreates these directories,
installs the selected applications and replaces the disk image. `share/music/` is preserved.
Changes made only inside the old disk image will be lost.

To boot straight into NMidi, build the single-application image.

```bash
unset NEMU_DISABLE_JIT
make -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nmidi FS_MODE=fat32 NEMUFLAGS=-b update run
```

To launch NMidi alongside the other applications in the default [NWM image](../../../nanos-lite/NWM.md),
use this command instead.

```bash
unset NEMU_DISABLE_JIT
make -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=nwm FS_MODE=fat32 NEMUFLAGS=-b update run
```

Include `nmidi` in `NAVY_APPS` when customising the application list. NMidi embeds its fonts.
NWM also needs `/share/fonts/Courier-7.bdf` and `/share/fonts/Courier-8.bdf` in the guest.

## Browse and play

NMidi opens `/share/music` or falls back to `/`. Click a folder to enter it or a file to play it.
The player shows elapsed and total time, SMF format, track count and time base.
The keyboard icon at the top right opens the shortcut guide.

- **File list.** The wheel scrolls three rows at a time over the list, keeping the selection and
  current track unchanged. Use the navigation keys to bring the selection back into view.
  Purple marks the selection. The loaded file has a green title and four animated bars during playback.
- **Seeking.** Hover over the timeline to preview a time. Hold the left button and drag to move
  the green bar, handle and time display. You can move off the bar while dragging.
  Release to seek once or press **Esc** to cancel. Playback continues during the preview.
  Seeking while paused keeps playback paused.
- **Pointer and controls.** Buttons and rows highlight on hover and press. The arrow changes
  to a pointing hand over controls, an open hand over the timeline and a closed hand during a drag.
  Click the volume value to toggle mute or the speed value to restore normal speed.
- **Channels.** The 16 meters show recent note velocities. Left-click a meter to toggle mute.
  Right-click to solo a channel and right-click it again to enable all channels.
  The settings persist across tracks. Click the reset icon beside **Channels** or press **C**
  to clear them. An unmuted channel resumes on its next note.

The playlist follows the loaded track's folder in filename order, even when you browse elsewhere.
Sequential playback stops after the last file. Manual previous and next controls wrap around.
If a file cannot be read or parsed, NMidi reports the error and keeps the loaded track.

From a guest shell you can pass a folder or file, for example `/bin/nmidi /share/music`
or `/bin/nmidi /share/music/test.mid`. The flat filesystem only supports opening a file
by its full path. Use FAT32 for directory browsing and folder playback.

### Keyboard shortcuts

| Key | Action |
| --- | --- |
| ↑ / ↓, Page Up / Page Down, Home / End | Move the selection, page through the list, jump to the first or last entry |
| Enter / Backspace / F6 | Open the selection, go to the parent folder, refresh |
| Space / S | Play or pause, stop and rewind |
| P / N | Previous or next track |
| ← / → | Seek back or forward five seconds |
| R | Cycle through sequential playback, repeat one and repeat folder |
| `-` / `=`, M | Adjust volume in 5% steps, toggle mute |
| `[` / `]`, 0 | Adjust speed in 10% steps, reset to 100% |
| C | Enable all channels |
| H / Q | Toggle help, quit immediately |
| Esc | Cancel a drag, otherwise close help or quit |

## File formats and UTF-8 names

NMidi accepts Standard MIDI Files (SMF 0 and 1) up to 2 MiB with a non-zero duration.
It supports tempo changes, PPQN and SMPTE timing, and SysEx. Speed ranges from 50% to 200%
without changing pitch.

Nanos-lite converts FAT32 long names from UTF-16LE to UTF-8 during listing and lookup.
NMidi measures and clips the displayed text by character and keeps the full path for opening.
The embedded fonts cover common Chinese characters, Japanese kana and Korean text.
A missing glyph appears as `?` and does not change the path.

- Each file or folder name can use up to 260 UTF-8 bytes. A malformed or oversized long name
  falls back to the 8.3 alias. Existing short aliases still work for lookup.
- A full NMidi path can use up to 511 bytes. Only ASCII letters are matched case-insensitively.
  Prepare multilingual names on the host before generating the image. Creating and renaming
  files inside the guest still requires ASCII names.

## Audio and display

NMidi queues 32 kHz, signed 16-bit stereo PCM in 512-frame blocks, targeting up to three blocks
(48 ms) of buffered audio. Pausing preserves the synthesiser state. After a seek, the firmware
receives instrument and controller settings before held notes are retriggered.
Envelopes and reverb can differ slightly from uninterrupted playback.

The minimum canvas is 380×240 pixels. The interface switches to 2× size when the canvas reaches
760×480. Resizing, maximising or restoring the NEMU window redraws the last submitted frame
even when NMidi is idle. NEMU preserves the guest aspect ratio and centres the picture.
The guest resolution and the size of the host pointer stay fixed.

During playback NMidi checks the timeline and meters about every 33 ms. Input triggers an
immediate check. NMidi normally sends only changed horizontal strips or list rows to the display.
An unchanged view needs no framebuffer writes.

### Reading the constants

| Example | Meaning | Definition |
| --- | --- | --- |
| `mint = 0x70e6c4` | The active track and seek preview use RGB bytes `70`, `e6` and `c4`. The canvas computes edge opacity separately. | [Interface palette](view.cpp) |
| `0x91` | The upper four bits identify `MIDI_NOTE_ON` (`0x90`). The lower four select channel index 1, shown as channel 2. A velocity of zero releases the key. | [MIDI message types](../../libs/libscore/include/navy_score.h) |
| `FRAMEBUFFER_SET_CURSOR` | The application writes a four-byte cursor ID. Request `0x40044e04` encodes the write direction, size 4, Navy group `N` and request number 4. | [Cursor commands](../../libs/libos/include/sys/framebuffer.h) and [request layout](../../libs/libos/include/sys/ioctl_request.h) |

## Troubleshooting and tests

| Symptom | What to check |
| --- | --- |
| `SC-55 busy` | Stop or quit the other player. A paused session still holds the synthesiser. |
| `Check SC-55 backend and ROMs` | Check the host backend, ROM directory and NEMU log. Rebuild NEMU if you prepared the backend after compiling it. |
| `No /dev/sc55 - run on NEMU` | Native Navy (`ISA=native`) supports the interface and file browser. Use Nanos-lite on NEMU for playback. |
| No sound | Check host SDL audio, `CONFIG_AUDIO_DUMMY` and whether `SDL_AUDIODRIVER` is set to `dummy`. |
| Silence near the end of one file | The timeline includes rests and may extend past the last audible note. Compare the same passage during uninterrupted playback. |
| The picture stays in the corner until a click | Rebuild the host with `make -C nemu` and restart NEMU. Run `bash tools/check-nemu-mouse-resize-axis.sh` from the repository root to check idle redraws and pointer coordinates. |
| New music is missing | Check the location under `fsimg/share/music/` and rebuild the image with `update`. |

For audio dropouts, set `export NEMU_AUDIO_STATS=1` before starting NEMU and inspect `underruns`
over a complete five-second interval of continuous playback. Pausing stops audio submission.
Changing tracks or seeking restarts the SC-55. These gaps can also count as underruns.

Run the host checks from the repository root. They cover browsing, MIDI parsing, timing, seeking,
device errors, shortcuts, mouse input and rendering at multiple sizes. They use synthetic test
data and require no ROMs or music files.

```bash
make -C navy-apps/apps/nmidi/tests check
```

## Regenerate the font assets (optional)

Normal builds use the two bundled bitmaps. [DM Sans Variable](https://github.com/googlefonts/dm-fonts/blob/d0520ba03bd780f5dccb3024854463d44f699b78/Sans/fonts/variable/DMSans%5Bopsz,wght%5D.ttf)
provides printable ASCII. [Noto Sans CJK JP 2.004](https://github.com/notofonts/noto-cjk/blob/Sans2.004/Sans/OTF/Japanese/NotoSansCJKjp-Regular.otf)
provides additional Basic Multilingual Plane glyphs stored as 16×16 cells with two bits
per pixel, indexed by code point. The [SIL Open Font License 1.1](assets/OFL.txt)
is embedded alongside the fonts.

Only regeneration needs the FreeType development package and `pkg-config` on the host.
Run these commands from `navy-apps/apps/nmidi/` with the font files linked above.

```bash
cc -std=c17 -O2 assets/pack.c $(pkg-config --cflags --libs freetype2) -o /tmp/nmidi-pack
/tmp/nmidi-pack /path/to/DMSans.ttf > /tmp/nmidi.4bpp && cp /tmp/nmidi.4bpp assets/dm-sans.4bpp
cc -std=c17 -O2 assets/pack-unicode.c $(pkg-config --cflags --libs freetype2) -o /tmp/nmidi-pack-unicode
/tmp/nmidi-pack-unicode /path/to/NotoSansCJKjp-Regular.otf > /tmp/nmidi.2bpp && cp /tmp/nmidi.2bpp assets/noto.2bpp
```
