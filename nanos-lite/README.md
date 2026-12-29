# Nanos-lite

Nanos-lite is the simplified version of Nanos (http://cslab.nju.edu.cn/opsystem).
It is ported to the [AM project](https://github.com/NJU-ProjectN/abstract-machine.git).
The original teaching kernel provides the following features:
* ramdisk device drivers
* ELF program loader
* memory management with paging
* a simple file system
  * with fix number and size of files
  * without directory
  * some device files
* 9 system calls
  * open, read, write, lseek, close, gettimeofday, brk, exit, execve
* scheduler with two tasks

This checkout also supports NWM with forked applications, per-process file
descriptors, pipes and shared canvases on RV32, RV64, x86 and MIPS32. See
[Running NWM on Nanos-lite](NWM.md) for the boot command, supported services and
verification checks.

## Running ONScripter

ONScripter is under `navy-apps/apps`, so build it through `NAVY_APPS` instead of
the default `NAVY_TESTS` path:

```sh
make -C nanos-lite ARCH=x86-nemu NANOS_INIT=onscripter NAVY_APPS=onscripter NAVY_TESTS="" FS_MODE=fat32 update run
```

`proc.c` passes the fixed `-r /share/games/ons` argv when booting
`/bin/onscripter`.

The default games image starts ONScripter in the foreground. Use F1 for
ONScripter, F2 for PAL (Chinese Paladin), F3 for FCEUX, F4 for Doom, and
F5 for Flappy Bird. Switching preserves each game's state.

## IPv4 client networking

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
bash tools/check-net-client.sh riscv64
bash tools/check-net-client.sh all
```

The kernel check runs without a user filesystem. The client check builds
with `NANOS_INIT=net-api` and `NANOS_NET_TEST=0`. Each engine boots the same
client from a fresh FAT32 disk twice. The first boot checks `ENETDOWN` with
the network off. The second enables host loopback for the test emulator and
connects to a temporary `127.0.0.1` service via the gateway's IPv4 address.
The kernel check exercises DNS separately. See the
[test matrix](../guide/devices.md#running-the-navy-network-client).

For a compile-only check, set `NAVY_HOME` to the Navy source tree and run
`make -C navy-apps/tests/net-api ISA=riscv64 app`. Add `NAVY_RUNTIME=cxx`
for the full C++ runtime.

To prepare a bootable client without starting it, run
`bash tools/prepare-net-client.sh riscv64`. Replace `riscv64` with
`riscv32`, `riscv32e`, `mips32` or `x86` as needed. The script prints a
fresh directory under `navy-apps/tests/net-api/build` with the matching host
emulator, `kernel.bin` and a private `build/ramdisk.img` containing
`/bin/net-api`. It leaves the installed Navy disk and NEMU configuration
alone. The RV64 package uses the full C++ runtime. The other targets use the
same C++23 source with the legacy runtime and header-only C++ facilities.

The client targets the local fixture at `10.0.2.2` port 18080 by default.
Its matching host service is `python3 tools/net-test-server.py --port 18080`.
For a later launch, use the prepared directory as `NAVY_HOME` and set
`NEMU_NET=slirp` and `NEMU_NET_HOST_LOOPBACK=1` for that emulator only.
The client checks a binary UDP echo and three separate TCP connections.

For a regular kernel, add `NANOS_NET=1` to the kernel build and use
`NEMU_NET=slirp` in the emulator environment. The kernel starts DHCP and
uses the advertised DNS server. Packet processing and lwIP timeouts run
on the kernel event path, including timer interrupts and syscall retries.
A missing controller or a kernel built without the stack reports `ENETDOWN`
to a client opening a socket.

### Client interface

- Include `<sys/socket.h>`, `<netinet/in.h>`, `<arpa/inet.h>` and `<unistd.h>`.
  Use `inet_pton` for IPv4 literals or `resolve_ipv4(name, &address)` for a DNS
  lookup. Use `htons` for the port. Both address and port use network byte order.
- Use `socket(AF_INET, SOCK_STREAM, 0)` or `socket(AF_INET, SOCK_DGRAM, 0)`,
  then `connect`, `send`, `recv` and `close`. Only zero send/receive flags are
  supported. Connected sockets also support `read` and `write`. Up to eight
  sockets can be open system-wide. Duplicates and forked descriptors share
  the same connection and status flags. The last close releases the socket.
- TCP may accept or return fewer bytes than requested. A zero result from
  a non-empty TCP receive means EOF. UDP preserves one pending datagram per
  socket. A short receive discards the remainder. IPv4 fragmentation is
  disabled, so a UDP payload of more than 1472 bytes returns `EMSGSIZE`.
- Blocking operations retry through the scheduler with a ten-second deadline
  per call. A timeout returns `ETIMEDOUT` and leaves the handle open. With
  `O_NONBLOCK`, `EAGAIN` means retry later and `EINPROGRESS` means a TCP
  connection is pending. Retry `connect` with the same peer to observe the
  result. Errors use the usual `-1` and `errno` convention in Navy.
- C++23 clients can use [`navy::Socket`](../navy-apps/libs/libos/include/navy/socket.h)
  for move-only ownership. The [network test client](../navy-apps/tests/net-api)
  covers C datagrams, C++ short writes and segmented stream reads.

This interface covers outbound IPv4 clients. Listening sockets, IPv6 and TLS
are outside its scope.
