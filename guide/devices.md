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
the client canvas. In games mode, Nanos-lite polls input on timer interrupts
and handles F1–F5 even when the current game never reads the keyboard.
Only the focused game receives ordinary input. NWM routes events to its clients.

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
| `write(fd, pcm, len)` | Queue signed 16-bit PCM in native byte order. Advance by the returned byte count and retry any remaining bytes. |

On Nanos-lite, a full queue blocks the writer or returns `EAGAIN` for
`O_NONBLOCK`. Each application group shares a PCM endpoint. AM copies
foreground samples into the ring buffer shared with the SDL audio callback.
Background queues drain at their configured rates without playing. A focus
change discards stale samples and applies the new group's format.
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
`CLOCK_MONOTONIC` uses uptime. AM's `AM_TIMER_CPUTIME` measures the host
emulation thread for [scheduler accounting](../nanos-lite/THREADS.md#cpu-time-and-focus).
New Navy programs have a 64-bit `time_t` on all three RISC-V targets.
Old 32-bit executables retain the original time layout and its 2038 limit.

Navy's [libam](../navy-apps/libs/libam/src/ioe.c) converts `gettimeofday()` to a UTC calendar
date for `AM_TIMER_RTC` and Unix microseconds for `AM_TIMER_REALTIME`.
`AM_TIMER_UPTIME` reports time since NDL initialisation in microseconds, based on millisecond ticks.

Open `/dev/serial` for writing. No configuration is required. Nanos-lite directs stdout and stderr
to the serial port by default. Native Navy sends serial output to the host's stderr.

## Disk

For a temporary session, set `NEMU_DISK_SNAPSHOT` to the path of an image
with complete 512-byte sectors. NEMU opens it read-only. Guest writes are
visible during the run and disappear on exit. Keep the file unchanged
while NEMU is running. An invalid snapshot stops the boot. This setting
covers the system disk only. It cannot protect files replaced by `make update`.

With the variable unset, NEMU first tries `$NAVY_HOME/build/ramdisk.img`,
then `CONFIG_DISK_IMG_PATH`.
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
RV32, RV32E+A and RV64. **The card is read-only by default.** The system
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

## Ethernet on NEMU

Native NEMU builds with `CONFIG_DEVICE` expose a raw Ethernet interface to AM.
The controller uses the same MMIO page at `0xa0001000` on x86, MIPS32,
RV32, RV32E and RV64. Run `make -C nemu menuconfig` from the repository root
and open **Devices → Enable Ethernet controller**. The controller is built by
default with **Default Ethernet backend** set to **Off**. Disabling the
controller omits the host backends and always reports an absent device.
With the controller enabled, `NEMU_NET` overrides the configured default
for one launch. Leave the variable unset to use the menu selection.

| Setting | Behaviour |
| --- | --- |
| Empty or `off` | The controller reports no device. |
| `loopback` | Each frame returns unchanged. Read it before sending another. |
| `slirp` | A user-mode IPv4 gateway handles frames. No TAP interface is needed. |
| `tap` | A Linux TAP carries Ethernet frames. The guest has its own MAC and can obtain a LAN DHCP lease. |

Selecting **Linux TAP** also exposes the interface name (default `nemu0`)
and guest MAC (empty generates a fresh address at boot). `NEMU_TAP` and
`NEMU_NET_MAC` override these settings. Supply the interface name when
switching to TAP from another default. Build Nanos-lite with `NANOS_NET=1`
to enable lwIP separately.

The build uses `pkg-config` to detect libslirp 4.7 or later. On Ubuntu, install
`pkg-config` and `libslirp-dev` and rebuild NEMU. Pass `NEMU_SLIRP=1` to Make
to require the dependency or `NEMU_SLIRP=0` to omit it. Requesting `slirp` at
runtime without a compiled backend stops NEMU with a diagnostic.

Loopback and slirp use MAC address `02:00:00:00:02:0f`. The first slirp DHCP lease is
`10.0.2.15/24`, the gateway is `10.0.2.2` and the DNS proxy is `10.0.2.3`.
Port forwarding and guest access to host loopback services are disabled by default.
Set `NEMU_NET_HOST_LOOPBACK=1` only for a trusted guest that needs to reach
the host's loopback services through `10.0.2.2`. This setting applies to the
whole slirp instance, including ports outside the test fixture.

The [AM driver](../abstract-machine/am/src/platform/nemu/ioe/net.c) transfers
14–1536 bytes per frame without an FCS. Check `AM_NET_STATUS` before each
transfer. A short receive buffer leaves the frame pending. Both slirp and TAP
can transmit while receiving and queue up to eight frames in arrival order.
Overflow drops the newest arrival. Loopback has one receive slot.
After checking `AM_NET_CONFIG`, read `AM_NET_MAC` for the six octets in wire
order. The read-only words at offsets `0x14` and `0x18` each start with the
least significant byte.

### Accessing a slirp guest service from the host

Select **User-mode IPv4 gateway (slirp)** and save rules under **Host port forwards**.
At launch, `NEMU_NET_HOSTFWD` replaces the list. An explicit empty value disables
forwarding for one run. Separate `protocol:host-port:guest-port` rules with commas
without spaces. Use lowercase `tcp` or `udp` and decimal ports 1–65535. Invalid
rules, duplicate host ports for the same protocol and bind failures stop startup.

```bash
make -C nanos-lite run NANOS_NET=1 NEMU_NET=slirp NEMU_NET_HOSTFWD=tcp:8080:80,udp:5353:53
```

Use a matching disk and start the services in the guest. For an HTTP server
listening on `0.0.0.0:80`, run `curl http://127.0.0.1:8080/` on the host.
Listeners bind only to IPv4 loopback and forward to the first DHCP address,
`10.0.2.15`. Leave `NEMU_NET_HOST_LOOPBACK` off unless the guest also needs
access in the opposite direction. Run `make -C nemu/tests/net test-hostfwd`
to check both TCP and UDP forwarding.

### Bridging a guest onto a LAN

Native Linux builds support [TAP](https://docs.kernel.org/networking/tuntap.html)
without libslirp. For direct access from other LAN devices, use an active
[Linux bridge](https://docs.kernel.org/networking/bridge.html) connected to
the target LAN. The example assumes `br0`, an uplink that allows additional
source MAC addresses and a LAN DHCP server for IPv4. An isolated bridge
needs a layer 2 uplink to reach the physical LAN.
[WSL 2 NAT](https://learn.microsoft.com/en-us/windows/wsl/networking)
alone does not provide one. Avoid moving a live management interface into
a new bridge.

#### Dedicated Ethernet port

From the repository root, use the following commands on Linux with iproute2,
Python 3 and `/dev/net/tun`. Replace `eth1` with a dedicated, unmanaged wired
port that is down and has no addresses or routes.

```bash
make -C nemu net-list
make -C nemu net-up eth1
make -C nemu net-status
make -C nanos-lite run NANOS_NET=1 NEMU_NET=tap NEMU_TAP=nemu0
make -C nemu net-down
```

The [helper](../tools/nemu-uplink.py) creates `br-nemu` and a TAP named
`nemu0` owned by the calling user, then connects the dedicated port.
Repeat `run` as needed. After NEMU exits, `net-down` reads the bridge alias,
removes the dedicated network and returns the port to its original down state.
Use `NEMU_BRIDGE` and `NEMU_TAP` to customise the names. If multiple managed
bridges exist, select one with `make -C nemu net-down NEMU_BRIDGE=br-nemu`.
The previous `net-up IFACE=eth1` and `net-down IFACE=eth1` forms also work.

For a single run, skip manual setup and teardown and select the port directly.

```bash
make -C nanos-lite run NANOS_NET=1 NEMU_UPLINK=eth1
```

`NEMU_UPLINK` selects TAP and rejects an explicit conflicting backend. After
the build succeeds, only the network helper uses sudo. NEMU runs as the calling
user. On exit or interruption, the helper removes the network it created.
A matching network created earlier with `net-up` is reused and left intact.
If the helper is forcibly killed, check `net-status` and use `net-down` to recover.

#### Existing bridge or manual setup

Skip bridge creation if a bridge already exists. To create a temporary bridge on
a **dedicated spare Ethernet port**, replace `enp3s0` with its name. The
port should be down, have no addresses or routes and be unmanaged by the
host's network manager. The host needs no IP on this bridge.

```bash
sudo ip link add br0 type bridge &&
    sudo ip link set br0 up &&
    sudo ip link set enp3s0 master br0 up
```

Once the bridge is ready, create the bundle and port from the repository root.
Only port creation and removal need network administration privileges.
The [helper](../tools/nemu-tap.sh) gives the calling sudo user ownership of
the new TAP and leaves existing interfaces, IP addresses and routes in place.

```bash
bash tools/prepare-net-client.sh riscv64 --tap
sudo bash tools/nemu-tap.sh up br0 nemu0
```

Change into the directory printed by the packaging command. Run NEMU as
your ordinary user and reserve the example MAC for just one guest.

```bash
NEMU_NET=tap NEMU_TAP=nemu0 NEMU_NET_MAC=02:4e:45:4d:55:01 \
    NEMU_DISK_SNAPSHOT="$PWD/build/ramdisk.img" NEMU_SDCARD= \
    SDL_VIDEODRIVER=dummy ./nemu -b kernel.bin
```

Use one persistent TAP and a unique unicast MAC per guest. Omitting
`NEMU_NET_MAC` generates a random locally administered address at each boot.
Set it explicitly to retain a DHCP identity. NEMU prints the actual MAC.
The `NANOS_NET=1` kernel prints `Network IPv4 …` when DHCP completes.
The bundled Navy process waits while the kernel handles DHCP, ARP and ICMP.
It opens no listening service. Ping the printed address from another machine
on the LAN, compare `ip neigh` with the MAC and check the DHCP server's lease.
Once NEMU exits, run `sudo bash tools/nemu-tap.sh down br0 nemu0` from the
repository root. If you created the dedicated temporary bridge above and
no other users remain, run `sudo ip link set enp3s0 nomaster down` to restore
the port, followed by `sudo ip link delete br0 type bridge`.

For an isolated check, Linux needs `/dev/net/tun`, user and network namespaces,
`iproute2`, `unshare`, `ping` and Python 3.10 or later. The tests create a
temporary bridge and put the peer in its own network namespace. DHCP traffic
stays on the test segment.

```bash
make -C nemu/tests/net test-config test-tap
bash tools/test-nemu-tap.sh
bash tools/test-nemu-uplink.sh
bash tools/check-net-tap.sh all
```

The [end-to-end test](../tools/check-net-tap.sh) disables libslirp and checks
DHCP, ARP, a ping initiated by the peer, a Navy UDP echo and three outbound TCP
streams. The [Navy server test](../navy-apps/tests/net-api/thread_server.cpp)
then binds UDP and TCP ports and accepts inbound connections. It checks
blocking and non-blocking calls, cancellation, queue order and the lifetime
of accepted connections after the listener closes.
The address `192.0.2.15` belongs to the isolated test segment only.

### Verifying the network without starting an application

Run these checks from the repository root with the relevant cross-compilers.
The Nanos-lite matrix covers RV32 and RV64 with the interpreter and JIT,
plus RV32E with the interpreter. The RV32E bare-metal check keeps A off.
The kernel and Navy client use RV32E+A. Guest x86 and MIPS32 support for
the threaded runtime is future work. The [bare-metal tests](../am-kernels/tests/net-slirp/main.c)
check device discovery, frame loopback and gateway ARP replies.

```bash
make -C nemu/tests/net test test-slirp
for isa in riscv32 riscv64 riscv32e; do
    bash tools/check-net-loopback.sh "$isa" --slirp || exit 1
    bash tools/check-net-stack.sh "$isa" || exit 1
done
```

Omit `test-slirp` and `--slirp` from the device and bare-metal checks to
test only the disabled and loopback modes.

The [kernel check](../tools/check-net-stack.sh) builds a separate Nanos-lite
image with two kernel threads and no user disk. It checks DHCP configuration,
timers across foreground switches, DNS, UDP, TCP, descriptor reuse, page
permissions and a real ten-second receive timeout. The script starts temporary
DNS and echo servers on `127.0.0.1` and opts into host loopback only for its
own emulator. The test resolver uses a private port after validating the
DHCP-supplied DNS address. No public network service is used by the guest.

### Running the Navy network client

With the cross-compilers and the [RV64 C++ runtime](../navy-apps/runtime/cxx/README.md)
ready, run the [end-to-end check](../tools/check-net-client.sh) from the repository root.

```bash
bash tools/check-net-client.sh all
```

Replace `all` with `riscv64`, `riscv32` or `riscv32e` to check one target.
Each of the five execution configurations boots twice, loading `/bin/net-api`
from a private copy-on-write view of the same FAT32 image.

The script checks the loader, serial output, host traffic and exit status.
JIT runs must also report a positive machine-wide JIT instruction count.

- With the network off, the client must report `ENETDOWN` and exit with
  status 1 without sending data. Only this case expects one `HIT BAD TRAP`.
- With the gateway enabled, the client connects to a temporary host loopback
  port via `10.0.2.2`. It checks a binary UDP echo and three TCP connections.
  Each connection checks 6144 bytes in both directions, reads to EOF and
  verifies descriptor closure after the C++ owner is destroyed.
- The same online boot tests cancellation during C++ socket cleanup and
  holds DNS replies until three queries overlap. Two threads open distinct
  TCP streams and each reads the other's reply. UDP tests cover a cancelled
  reader, descriptor reuse and two staggered reads on one socket. The first
  times out after ten seconds and the second receives its reply. Normal exit
  must produce one `HIT GOOD TRAP`.

See [Nanos-lite networking](../nanos-lite/README.md#ipv4-networking)
for the optional lwIP dependency and Navy's C and C++23 socket interfaces.
`bash tools/prepare-net-client.sh riscv64` builds the emulator, kernel and
private client disk without starting the guest. This standalone package
uses DHCP for DNS and runs only the sequential client. All three RISC-V targets use
the same C datagram test and C++23 TCP client. RV64 links the full C++
runtime. RV32 and RV32E+A use the C runtime with inline C++ utilities.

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
| Ethernet registers and frame buffers | `0xa0001000`–`0xa0001fff` |
| Framebuffer | `0xa1000000` |
| Audio samples | `0xa1400000` |
| SD card controller | `0xa3000000` |

## Checks

Run from the repository root. SDL's dummy drivers avoid opening a window or speakers on the host.
In NEMU, `CONFIG_VGA_SHOW_SCREEN` controls the window. Ordinary builds and
standalone network packages default to SDL audio output. **Devices → Enable
audio → Use dummy audio backend** is off by default. Headless test presets
can explicitly enable it to discard samples. For playback, also ensure
`SDL_AUDIODRIVER` is not set to `dummy`.

```bash
source scripts/setup-env.sh
SDL_VIDEODRIVER=dummy make -C navy-apps/tests/framebuffer-test ISA=native run
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy make -C navy-apps/tests/audio-test ISA=native run
bash tools/check-input-devices.sh
bash tools/check-nemu-mouse-resize-axis.sh
make -C nemu/tests/sdcard test
for isa in riscv64 riscv32 riscv32e; do bash tools/check-sdcard.sh "$isa"; done
```

For repeatable mouse input, set `NEMU_MOUSE_SCRIPT='move:42,17;down:left;wheel:-1,2;up:left'` before launching NEMU.
