#!/usr/bin/env bash
# Exercise the real UART, AM, scheduler and Navy descriptors in a private image.
set -euo pipefail
cd "$(dirname -- "${BASH_SOURCE[0]}")/.."
source tools/test-workspace.sh
setup_test_workspace serial-check
prepare_guest_workspace navy-apps/tests/serial-test
unset ISA ARCH NEMU_DEFCONFIG CROSS_COMPILE NEMU_EXIT_AFTER_INSTR NEMU_DISABLE_JIT
if (( $# == 0 )); then
    set -- riscv64 riscv32 riscv32e
fi

for isa in "$@"; do
    machine="$isa"
    case "$isa" in
        riscv32|riscv64) preset="$isa-am-headless-jit_defconfig" ;;
        riscv32e) machine=riscv32; preset=riscv32e-nanos-headless_defconfig ;;
        *) echo "Unsupported ISA: $isa" >&2; exit 2 ;;
    esac
    echo "Building serial-test for $isa"
    log="$test_dir/$isa-build.log"
    trap 'tail -45 "$log" >&2' ERR
    make -s -C "$NEMU_HOME" "$preset" >"$log" 2>&1
    make -s -C "$NEMU_HOME" -j"${JOBS:-4}" SC55_PREPARED=0 SCEMU_PREPARED=0 app >>"$log" 2>&1
    make -s -C "$NAVY_HOME" ISA="$isa" FS_MODE=fat32 APPS="" TESTS=serial-test ramdisk >>"$log" 2>&1
    make -s -C "$test_dir/nanos-lite" -j"${JOBS:-4}" ARCH="$isa-nemu" NANOS_INIT=serial-test FS_MODE=fat32 image >>"$log" 2>&1
    trap - ERR

    python3 - "$NEMU_HOME/build/$machine-nemu-interpreter" "$test_dir/nanos-lite/build/nanos-lite-$isa-nemu.bin" <<'PY'
import os
import select
import subprocess
import sys
import tempfile
from pathlib import Path

command = [sys.argv[1], "-b", sys.argv[2]]
passed = b"SERIAL_TEST: output\nSERIAL_TEST: PASS\n"
payload = bytes(range(256)) * 65 + b"uart\x00\xff"


def wait_for_echo(process, suffix):
    data = bytearray()
    while not data.endswith(suffix):
        if not select.select([process.stderr], [], [], 10)[0]:
            raise TimeoutError(f"waiting for {suffix!r}, received {data[-200:]!r}")
        part = os.read(process.stderr.fileno(), 4096)
        if not part:
            raise RuntimeError(f"unexpected exit: {data[-400:]!r}")
        data.extend(part)


# With input disabled, boot and EOF must not depend on host stdin.
result = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, timeout=30,
                        env=dict(os.environ, NEMU_SERIAL_INPUT="off"))
if result.returncode or not result.stderr.endswith(passed) or b"uart> " in result.stderr:
    raise RuntimeError(f"disabled input failed: {result.stderr[-400:]!r}")

# A regular file makes all bytes immediately available, exercising one
# unaligned guest write larger than two pages and draining RX before EOF.
with tempfile.TemporaryFile() as stream:
    stream.write(payload)
    stream.seek(0)
    result = subprocess.run(command, stdin=stream, capture_output=True, timeout=30,
                            env=dict(os.environ, NEMU_SERIAL_INPUT="stdin", NEMU_DISABLE_JIT="1"))
    if result.returncode or not result.stderr.endswith(payload + passed) or b"HIT GOOD TRAP" not in result.stdout:
        raise RuntimeError(f"bulk transfer failed: {result.stderr[-400:]!r}")

# Wait for the guest prompt before sending anything. Send the next bytes
# only after the first echo, so a blocking reader must be able to wake up.
fifo = Path(sys.argv[2]).with_suffix(".fifo")
os.mkfifo(fifo)
for source in ("stdin", str(fifo)):
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                          stderr=subprocess.PIPE, env=dict(os.environ, NEMU_SERIAL_INPUT=source)) as process:
        try:
            wait_for_echo(process, b"uart> ")
            for message in (b"\xff", b"hello\x00world"):
                if source == "stdin":
                    process.stdin.write(message)
                    process.stdin.flush()
                else:
                    # Reopening the FIFO must keep the same console alive.
                    fd = os.open(fifo, os.O_WRONLY | os.O_NONBLOCK)
                    with os.fdopen(fd, "wb", buffering=0) as writer:
                        writer.write(message)
                wait_for_echo(process, message)
            if source == "stdin":
                _, output = process.communicate(timeout=10)
                if process.returncode or output != passed:
                    raise RuntimeError(f"bad EOF or unexpected output: {output[-400:]!r}")
        finally:
            if process.poll() is None:
                process.kill()
print("PASS: UART bulk output, binary input, poll, blocking read, EOF and FIFO reconnect")
PY
done
