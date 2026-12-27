# NavyMusicPlayer

English · [简体中文](README.zh-CN.md)

Browse folders and play WAV, FLAC and MIDI files in one playlist. WAV and FLAC
work on Linux and Nanos-lite. MIDI uses NEMU's optional SC-55 synthesiser.

## Play music on Linux

Put your music in `navy-apps/fsimg/share/music/`. You can keep subfolders and UTF-8 filenames.
From the repository root, run the following in Bash with GCC, G++, Make, Git and SDL2
development files installed. The first build fetches [libFLAC 1.5.0](../../libs/libflac/Makefile).

```bash
source scripts/setup-env.sh
make -C navy-apps/apps/NavyMusicPlayer ISA=native run
```

Click a file to play it. Tracks play in filename order from the same folder, even if
you browse elsewhere. Drag the timeline to seek or press **H** for all shortcuts.

| Keys | Action |
| --- | --- |
| ↑ / ↓, Enter, Backspace | Select, open, go up a folder |
| Space, S | Play or pause, stop |
| P / N, ← / → | Previous or next track, seek by five seconds |
| R | Switch between sequential play, repeat track and repeat folder |
| `-` / `=`, M | Adjust volume, toggle mute |
| `[` / `]`, 0 | Adjust speed, reset to normal |
| Q | Quit |

## Run on NEMU

For **MIDI only**, run `bash scripts/setup-doom-sc55.sh --rom-dir /path/to/roms`
with your own SC-55 v1.21 ROMs before building NEMU. The ROMs stay on the host.

Follow the [RV64 setup](../../../README.md#quick-start) and install the
[guest toolchain](../../tests/toolchain-test/README.md). Copy your music into
`navy-apps/fsimg/share/music/` and [back up your data](../../README.md#file-system-image).
This command rebuilds the FAT32 image and boots straight into the player.

```bash
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=NavyMusicPlayer FS_MODE=fat32 NEMUFLAGS=-b update run
```

For `NANOS_INIT=nwm`, follow the [desktop instructions](../../../README.md#start-the-desktop).
Omit `update` to reuse a matching image. If only the music has changed,
[repack the image](../../../guide/devices.md#disk) to keep the installed applications.

## Supported files

- **MIDI** supports `.mid` and `.midi` files in SMF formats 0 and 1 up to 2 MiB.
  Click a channel to mute it, right-click to solo it or press **C** to enable all channels.
- **WAV and FLAC** support mono and stereo at 8–192 kHz. Use uncompressed PCM
  or 32-bit float for WAV and native FLAC streams for `.flac`.

The guest command `/bin/NavyMusicPlayer /share/music` opens a folder. Pass a full
file path to play a track directly. Folder browsing requires FAT32 on Nanos-lite.

## Tests and licences

Run `make -C navy-apps/apps/NavyMusicPlayer/tests check` on the host. No ROMs or music files are needed.

The [DM Sans and Noto Sans CJK JP bitmaps](assets/README.md) remain under the
[SIL Open Font License 1.1](assets/OFL.txt). Keep the notices with the fonts.
Include readable copies of `OFL.txt` and [`COPYING.Xiph`](assets/COPYING.Xiph)
when distributing the player or a disk image.
