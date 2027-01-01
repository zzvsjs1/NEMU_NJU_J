# NavyMusicPlayer

English · [简体中文](README.zh-CN.md)

Browse folders and play WAV, FLAC and MIDI files in one playlist. WAV and FLAC
work on Linux and Nanos-lite. On NEMU, MIDI can use the SC-55, SC-88Pro or SD-90.
The player starts at 100% volume. Press **M** to mute or restore the previous level.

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

For WAV and FLAC playback, skip to [Boot the player](#boot-the-player).

### Optional MIDI setup

For **MIDI only**, prepare the desired synthesiser before building NEMU.
Both backends are optional and can be installed together. The ROMs stay on the host.

| Key | Synthesiser | Guest device | Sample rate | MIDI inputs |
| --- | --- | --- | --- | --- |
| **1** | SC-55 (default) | `/dev/sc55` | 32 kHz | A |
| **2** | SC-88Pro | `/dev/sc88pro` | 32 kHz | A and B |
| **3** | SD-90 | `/dev/sd90` | 44.1 kHz | A and B |

Click the model in the title bar or press **D** to cycle through the three models.
During WAV or FLAC playback the choice applies to the next MIDI track.
During MIDI playback the old audio queue plays out while the new synthesiser starts.
The first switch can take a moment while the firmware boots. Switching or seeking
restores channel settings and re-triggers held notes at the new position. Envelopes
and effects restart, so a sustained sound can change at the join.

For the SC-55, run `bash scripts/setup-doom-sc55.sh --rom-dir /path/to/roms`
with your own v1.21 ROMs. For the SC-88Pro and SD-90, install Git, CMake 3.16 or later, a C++20
compiler and the zlib development files, then run the following from the repository root.

```bash
bash scripts/setup-scemu.sh --rom-dir "/path/to/Complete - Emulator"
```

The directory can contain either or both sets. Use the joined wave images in
[sound chip address order](https://github.com/superctr/sound-carcass/blob/master/docs/roms.md#descrambled-wave-roms).

| Directory | Program | Wave image |
| --- | --- | --- |
| `SC-88Pro/` | `sc88pro_control.bin` | `Combined Wave/sc88pro_wave.bin` (20 MiB) |
| `SD-90/` | `sd90_v1.03.bin` | `sd80wave.bin` (32 MiB, shared with SD-80) |

Setup verifies and copies the selected files into `nemu/tools/scemu/roms/`, which Git ignores.
On WSL the original Windows drive is only needed during setup. To override the local directory
at runtime, set `NEMU_SCEMU_ROM_DIR` to a directory with the same layout.

The setup scripts fetch the latest commit on each project's default branch directly from
GitHub. The SC-55 uses [Nuked-SC55](https://github.com/jcmoyer/Nuked-SC55). The SC-88Pro and
SD-90 use [Sound Carcass](https://github.com/superctr/sound-carcass) with its matching SLJIT
revision. To update without copying the ROMs again, run the relevant setup commands
in a configured shell, then rebuild NEMU.

```bash
bash scripts/setup-doom-sc55.sh --source-only
bash scripts/setup-scemu.sh --source-only
make -C nemu
```

Updates require a clean checkout and a fast-forward. Setup checks the SC-55 patches and
fetches the required SLJIT commit before updating the respective sources. The first online
update keeps the old SC-55 release in `navy-apps/apps/doom/sc55/upstream.0.7.0/` and any
previous Sound Carcass archive installation in `nemu/tools/scemu/upstream.archive/`.
Normal builds work offline.

For a fresh offline installation of Sound Carcass, set `SCEMU_ARCHIVE_DIR` to a directory containing the pinned
`sound-carcass.tar.gz` and `sljit.tar.gz` archives. Setup checks their SHA-256 digests.
With this option, an existing installation is reused.

### Boot the player

Follow the [RV64 setup](../../../README.md#quick-start) and install the
[guest toolchain](../../tests/toolchain-test/README.md). Use a working SDL display
and make Python 3 available as both `python` and `python3`. Some application
dependencies use SSH. Run the following command in the same Bash session
from the repository root.

**Back up guest data first.** The `update` target [replaces the disk image and
recreates selected directories](../../README.md#file-system-image). Copy your music
into `navy-apps/fsimg/share/music/` before building the FAT32 image.

```bash
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=NavyMusicPlayer FS_MODE=fat32 NEMUFLAGS=-b update run
```

When upgrading from a single MIDI device, rebuild Nanos-lite and replace the player in the guest image.
Omit `update` to reuse a matching image. If only the music has changed,
[repack the image](../../../guide/devices.md#disk) to keep the installed applications.

To save these [kernel settings](../../../nanos-lite/README.md#kernel-configuration),
run `make -C nanos-lite menuconfig`. Choose **RV64**, **Single Navy application or test**
and **FAT32**. Enter `NavyMusicPlayer` as the program name. Check the saved settings
with `make -C nanos-lite showconfig`.

## Supported files

- **MIDI** supports `.mid` and `.midi` files in SMF formats 0 and 1 up to 2 MiB.
  Click a channel to mute it, right-click to solo it or press **C** to enable all channels.
  On dual-input models, click the port label or press **B** to view A or B. Both ports keep
  playing. The MIDI Port meta-event (`FF 21 01 pp`) selects port 0 or 1 for subsequent events
  on that track. Tracks begin on A. Other port numbers are ignored on dual-input models.
  The SC-55 retains its original single-input merge.
- **WAV and FLAC** support mono and stereo at 8–192 kHz. Use uncompressed PCM
  or 32-bit float for WAV and native FLAC streams for `.flac`.

The player accepts a folder or a full file path as its first argument.
A file path starts playback immediately. Folder browsing requires FAT32 on Nanos-lite.

## Tests and licences

Run `make -C navy-apps/apps/NavyMusicPlayer/tests check` on the host. No ROMs or music files are needed.
With both new ROM sets installed and NEMU devices enabled, `make -C nemu check-scemu`
checks the two devices together and compares their PCM with separate runs at different block sizes.
For the SC-55, run `make -C navy-apps/apps/doom -f tests/firmware_timing.mk check`.
Repeat with `tests/h8.mk` and `tests/pcm_voice.mk` to check the instruction and PCM implementations.

The optional [Sound Carcass](https://github.com/superctr/sound-carcass)
backend uses [SLJIT](https://github.com/zherczeg/sljit).
When distributing a linked NEMU binary, include their licence notices from
`nemu/tools/scemu/upstream/LICENSE` and `nemu/tools/scemu/upstream/thirdparty/sljit/LICENSE`.
Keep proprietary ROMs out of distributions.

The [DM Sans and Noto Sans CJK JP bitmaps](assets/README.md) remain under the
[SIL Open Font License 1.1](assets/OFL.txt). Keep the notices with the fonts.
Include readable copies of `OFL.txt` and [`COPYING.Xiph`](assets/COPYING.Xiph)
when distributing the player or a disk image.
