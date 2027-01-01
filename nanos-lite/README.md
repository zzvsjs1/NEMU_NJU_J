# Nanos-lite

Nanos-lite runs on [AbstractMachine](../abstract-machine). It loads ELF
programs from a disk image, manages paged address spaces and schedules
threads on a single emulated CPU. Every runnable application can make progress
while another has focus.

- [Scheduling and threads](THREADS.md) covers the 4∶1 policy, pthread and
  C++ support on all three RISC-V targets, timers, testing and performance.
- [Processes and IPC](IPC.md) covers process creation, pipes, shared memory
  and descriptor inheritance.
- [Navy images](../navy-apps/README.md#file-system-image) describes the files
  replaced by `update`. Back up guest data before using that target.

[NWM](../navy-apps/apps/nwm/README.md) and [NTerm](../navy-apps/apps/nterm/README.md)
are no longer maintained. The desktop boot options and automatic terminal
restart have been removed. If you saved a desktop configuration, use
`make -C nanos-lite menuconfig` to select a supported programme and rebuild
the matching disk image before booting.

## Kernel configuration

From the repository root, open the Nanos-lite menu and save your choices.
The menu reuses the host Kconfig tools in NEMU. It needs Flex, Bison and
the ncurses development headers.

```bash
source scripts/setup-env.sh
cd nanos-lite
make menuconfig
make showconfig
```

Choose the same architecture as the emulated CPU. The menu defaults to
RV64, the games launcher, FAT32 and networking disabled. For a single
programme, select **Boot programme → Single Navy application or test**
and enter its directory name, such as `hello`. **Scheduling and diagnostics**
controls the scheduling policy, timer frequency, statistics and syscall trace.

The menu saves `nanos-lite/.config` locally. It leaves `nemu/.config`
and the Navy disk alone. To use networking, enable **IPv4 networking
(lwIP and sockets)** here and configure Ethernet and its backend in
NEMU separately. Enabling lwIP does not create a host TAP interface.

After changing the architecture, boot programme or file system, back up
any guest data and rebuild the disk before starting the kernel. Run the
two commands in sequence so the kernel sees the finished disk.

```bash
make -j12 update && make -j12 run
```

For kernel-only changes such as enabling lwIP, use `make -j12 run` with
the existing matching disk. Command-line assignments take precedence
over saved choices for one invocation, e.g. `make NANOS_NET=0 run`.
Without a saved configuration, the existing environment defaults apply,
including the RV32 target from `setup-env.sh`.

`make clean` keeps the configuration. Use `make olddefconfig` to fill in
new settings with defaults or `make defconfig` to reset all menu choices.
Run `bash tools/check-nanos-config.sh` from the repository root to check
configuration handling in a temporary directory.

## Running ONScripter

Put the unpacked data in `navy-apps/apps/onscripter/game/`. Its top level
must contain `0.txt`, `00.txt`, `nscript.dat` or `nscript.___`. Keep the
originals outside `navy-apps/fsimg/share/games/`, which `update` recreates.

To build a single-application image, start in the repository root. The
preset replaces `nemu/.config` and `update` replaces the disk image.

```bash
source scripts/setup-env.sh
make -C nemu riscv64-am-sdl_defconfig
make -j1 -C nanos-lite ARCH=riscv64-nemu NANOS_INIT=onscripter NAVY_APPS=onscripter NAVY_TESTS="" FS_MODE=fat32 update run
```

The single-application entry passes only `argv[0]`. The `games` launcher
also passes `-r /share/games/ons` to ONScripter.

The default games image starts ONScripter in the foreground. Use F1 for
ONScripter, F2 for PAL (Chinese Paladin), F3 for FCEUX, F4 for Doom, and
F5 for Flappy Bird. The focused group has weight four. Each other group has
weight one and keeps its display contents while it runs. Only the focused
group sends sound to the host.

## IPv4 networking

Networking is opt-in. The first `NANOS_NET=1` build fetches
[lwIP 2.2.1](https://github.com/lwip-tcpip/lwip/tree/77dcd25a72509eb83f72b033d219b1d40cd8eb95)
into `nanos-lite/vendor/lwip`. The [dependency rule](vendor/Makefile) checks
the commit and upstream source files. Run `make -C nanos-lite/vendor prepare`
ahead of time to prepare an offline build. A standard kernel build leaves
the dependency untouched. The host gateway requires libslirp 4.7 or later
and pkg-config. See [NEMU Ethernet](../guide/devices.md#ethernet-on-nemu).

From the repository root, run the kernel-only check or boot the actual
[Navy client](../navy-apps/tests/net-api). The RV64 client requires the
prepared [RV64 C++ runtime](../navy-apps/runtime/cxx/README.md).

```bash
bash tools/check-net-stack.sh riscv64
bash tools/check-net-client.sh all
bash tools/check-net-tap.sh all
```

The kernel check runs without a user filesystem. The client check builds
with `NANOS_INIT=net-api` and `NANOS_NET_TEST=0`. Each engine boots the same
client from a fresh FAT32 disk twice. The first boot checks `ENETDOWN` with
the network off. The second enables host loopback for the test emulator and
connects to a temporary `127.0.0.1` service via the gateway's IPv4 address.
The automated client also starts pthreads. Its private kernel uses the
fixture's DNS port so replies can be held until several lookups overlap.
The test cancels one lookup before its reply, exchanges two TCP streams
concurrently and checks independent receive deadlines on a shared UDP
socket. It also replaces a descriptor while threads wait in `recv` and
`poll`, which must report `EBADF` and `POLLNVAL`, respectively.
The kernel check exercises DNS, abandoned lookups, send-buffer pressure and
timeouts as well. A blocked sender waits for credit on its own connection.
Exhausting a shared buffer pool without an outstanding acknowledgement
returns `ENOBUFS`. See the
[test matrix](../guide/devices.md#running-the-navy-network-client).

For a compile-only check, set `NAVY_HOME` to the Navy source tree and run
`make -C navy-apps/tests/net-api ISA=riscv64 app`. Add `NAVY_RUNTIME=cxx`
for the full C++ runtime.

To prepare a bootable client without starting it, run
`bash tools/prepare-net-client.sh riscv64`. Replace `riscv64` with
`riscv32` or `riscv32e` as needed. The script prints a
fresh directory under `navy-apps/tests/net-api/build` with the matching host
emulator, `kernel.bin` and a private `build/ramdisk.img` containing
`/bin/net-api`. It leaves the installed Navy disk and NEMU configuration
alone. The RV64 package uses the full C++ runtime. The other targets use the
same C++23 source with Navy's C runtime and header-only C++ facilities.

The client targets the local fixture at `10.0.2.2` port 18080 by default.
Its matching host service is `python3 tools/net-test-server.py --port 18080`.
For a later launch, use the prepared directory as `NAVY_HOME` and set
`NEMU_NET=slirp` and `NEMU_NET_HOST_LOOPBACK=1` for that emulator only.
The client checks a binary UDP echo and three separate TCP connections.

For a regular kernel, add `NANOS_NET=1` to the kernel build. Set
`NEMU_NET=slirp` for the virtual gateway or use a [bridged Linux TAP](../guide/devices.md#bridging-a-guest-onto-a-lan)
for a separate LAN identity. The kernel reads the MAC from AM, starts DHCP,
prints its IPv4 address and uses the advertised DNS server.
`bash tools/prepare-net-client.sh riscv64 --tap` packages a waiting Navy
process so the guest can answer ARP and ping without connecting to a test peer.
Packet processing and lwIP timeouts run
on the kernel event path, including timer interrupts and syscall retries.
A missing controller or a kernel built without the stack reports `ENETDOWN`
to a client opening a socket.

### Socket interface

- Include `<sys/socket.h>`, `<netinet/in.h>`, `<arpa/inet.h>` and `<unistd.h>`.
  Use `inet_pton` for IPv4 literals or `resolve_ipv4(name, &address)` for a DNS
  lookup. The underlying `SYS_getaddrinfo` returns one IPv4 address. IPv6,
  service names and address lists are unsupported. Use `htons` for the port.
  Both address and port use network byte order.
- Use `socket(AF_INET, SOCK_STREAM, 0)` or `socket(AF_INET, SOCK_DGRAM, 0)`,
  then `connect`, `send`, `recv` and `close`. Only zero send/receive flags are
  supported. Connected sockets also support `read` and `write`. Up to eight
  sockets can be open system-wide. Duplicates and forked descriptors share
  the same connection and status flags. The last close releases the socket.
- TCP may accept or return fewer bytes than requested. A zero result from
  a non-empty TCP receive means EOF. UDP preserves one pending datagram per
  socket. A short receive discards the remainder. IPv4 fragmentation is
  disabled, so a UDP payload of more than 1472 bytes returns `EMSGSIZE`.
- Blocking connect, send, receive and DNS operations retry through the scheduler with a ten-second deadline
  per call. A timeout returns `ETIMEDOUT` and leaves the handle open. With
  `O_NONBLOCK`, `EAGAIN` means retry later and `EINPROGRESS` means a TCP
  connection is pending. Retry `connect` with the same peer to observe the
  result. Errors use the usual `-1` and `errno` convention in Navy.
- C++23 clients can use [`navy::Socket`](../navy-apps/libs/libos/include/navy/socket.h)
  for move-only ownership. The [network test client](../navy-apps/tests/net-api)
  covers C datagrams, C++ short writes and segmented stream reads.

### Serving connections

Use `bind` with a local IPv4 address or `INADDR_ANY` and a port in network
byte order. Wildcard binding works before DHCP completes. A non-local
address returns `EADDRNOTAVAIL`. Port zero selects an ephemeral port. A
bound UDP socket can receive datagrams before `connect`. To send a reply
with `send`, first connect to a known peer. There is no `recvfrom` or
`sendto` interface yet.

For TCP, call `listen(fd, backlog)`, then `accept(fd, address, length)`.
Listening without a preceding bind selects a wildcard address and an
ephemeral port. The backlog is clamped to 1 through `SOMAXCONN` (7).
Listeners, pending connections and accepted sockets share the system-wide
pool of eight sockets. A full pool can prevent new connections.

- Use `poll` with `POLLIN` to wait for a pending connection. Blocking
  `accept` waits indefinitely and supports thread cancellation.
  A non-blocking listener returns `EAGAIN` when the queue is empty.
- Supply a `socklen_t` containing the buffer capacity. On success the kernel
  copies the available prefix and returns the full peer address length.
  Pass two null pointers to skip the peer address. Invalid output buffers
  and descriptor exhaustion leave the connection queued.
- Each successful call returns an independent blocking descriptor.
  Closing the last listener descriptor discards only unaccepted connections.
  In C++, `listener.accept(&peer)` returns a new owning `navy::Socket`.
  Check the returned object before using it.

The [isolated TAP test](../navy-apps/tests/net-api/thread_server.cpp)
exercises both directions. The standalone TAP package stays idle and
opens no service. For inbound LAN connections use a bridged TAP and
start your own server application. For host-only access with slirp,
use [port forwarding](../guide/devices.md#accessing-a-slirp-guest-service-from-the-host),
for example `NEMU_NET_HOSTFWD=tcp:8080:80` for a guest HTTP server on port 80.

### Socket ownership and thread cancellation

In Navy, `Socket::close()` releases its descriptor before honouring a pending
cancellation. Destruction and move assignment finish their cleanup without
a cancellation point and preserve `errno`. Arrange for one owner to establish
the connection. When another thread borrows the socket, join it before
moving or destroying the owner.

Navy's [pthread runtime](../navy-apps/runtime/cxx/README.md#regression-coverage-and-current-limits)
runs cleanup handlers on cancellation but does not unwind automatic C++
objects. Prefer returning normally from a worker. If a cancellable worker
owns a local socket, register a handler with `pthread_cleanup_push` before
the first cancellation point and pair it with `pthread_cleanup_pop` in the
same scope. See [the owning worker example](../navy-apps/tests/net-api/thread_socket.cpp).

The socket interface currently supports IPv4. IPv6 and TLS are unavailable.
