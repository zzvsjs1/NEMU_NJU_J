# Processes and IPC on Nanos-lite

## Supported services and limits

| Service | Behaviour |
| --- | --- |
| `fork` | Copies private pages, retains shared mappings and returns a distinct child PID |
| `execve` | Replaces the calling image and closes descriptors marked close-on-exec |
| `exit`, `waitpid` | Wait for a specific PID or any child, optionally with `WNOHANG` |
| `pipe`, `pipe2` | Blocking or non-blocking byte streams, EOF, `EAGAIN` and `EPIPE`. Writes up to 4 KiB are atomic |
| `dup`, `dup2`, `fcntl` | Shared file offsets and status flags, with separate close-on-exec flags per descriptor |
| `memfd_create`, `ftruncate` | Page-backed memory files. Growth keeps existing page addresses stable |
| `mmap`, `munmap` | Shared memory-file mappings and private anonymous mappings with read or read/write access |

Unsupported mapping flags and protection combinations return an error. Memory
files cannot shrink while mapped. In that case `ftruncate` returns `EBUSY`. Unmap first, then
resize. Partial unmapping is supported for regions created by `mmap`.

There are 128 descriptors per process, 512 shared open descriptions, 64 pipes,
64 memory files and 64 mapping records per process. Thread stacks and TLS
reservations share that mapping budget. The initial process occupies slot zero of
20 process slots. Forked children inherit the CPU budget and devices of
their parent’s application group. A child awaiting `waitpid` still holds its
slot. The system supports 64 thread slots across all applications. Memory or
other resource limits may be reached earlier. General signals, process groups
in `waitpid`, arbitrary disk-file mappings and changing mapping protections
are unsupported.

System call numbers 52–54 are reserved for binary compatibility. Calls to
these retired numbers return `-ENOSYS`. The socket calls `bind`, `listen`
and `accept` retain numbers 55–57.

## Verification

Run the audio and IPC checks from the repository root. The runner builds
private guest images for RV32, RV32E+A and RV64. Pass an ISA such as
`riscv64` to select just one. Set `KEEP_TEST_ARTIFACTS=1` to keep the logs.

```bash
bash tools/check-nanos-ipc.sh
make -C nanos-lite/tests/fat32 test
make -C nanos-lite/tests/fs-ipc test
make -C nanos-lite/tests/mm test
```

The guest IPC test covers fork isolation, descriptor inheritance across
`execve`, shared-memory lifetime, pipe behaviour, partial unmap and repeated
allocation totalling more than guest RAM.
