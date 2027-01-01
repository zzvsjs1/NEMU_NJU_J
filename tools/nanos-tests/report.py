"""Check the final serial log as well as the execution engine and CPU accounting."""

import os
import re
import sys
from pathlib import Path


MARKERS = {
    "single-test": [],
    "thread-test": [
        "THREAD-TEST preemption TLS keys errno PASS",
        "THREAD-TEST lifecycle detach exhaustion PASS",
        "THREAD-TEST mutex rwlock barrier once condvar heap stdio PASS",
        "THREAD-TEST deferred cancellation cleanup once retry PASS",
        "THREAD-TEST fork atfork exec PASS",
        "THREAD-TEST main exited first PASS",
        "THREAD-TEST PASS",
    ],
    "cpp-thread-test": [
        "CPP-THREAD-TEST pthread exit cancellation cleanup TLS keys PASS",
        "CPP-THREAD-TEST atomics TLS exceptions guards PASS",
        "CPP-THREAD-TEST stop barrier atomic wait future PASS",
        "CPP-THREAD-TEST timed waits mutex lifetime once PASS",
        "CPP-THREAD-TEST PASS",
    ],
    "miniSDL-thread-test": ["MINISDL_THREAD_TEST: PASS"],
    "wait-test": ["WAIT-TEST PASS"],
    "group-test": [],
}


def require(condition, message):
    if not condition:
        raise SystemExit(f"{path}: {message}")


def records(prefix):
    for line in log.splitlines():
        if line.startswith(prefix):
            yield {k: int(v, 0) for k, v in re.findall(r"(\w+)=(0x[\da-fA-F]+|\d+)", line)}


def check_shares(switches):
    # Use only a common window with all five groups runnable. Once the
    # first game finishes, its remaining CPU share belongs to the others.
    samples = []
    for block in log.split("SCHED SAMPLE ")[1:]:
        if "focus=0 " not in block.splitlines()[0]:
            continue

        batch = {}
        for match in re.finditer(r"^SCHED GROUP group=(\d+) cpu_us=(\d+) ready=0x([\da-fA-F]+)\b", block, re.M):
            group, cpu, mask = match.groups()
            batch.setdefault(int(group), (int(cpu), int(mask, 16).bit_count()))

        if sorted(batch) == list(range(5)) and [batch[i][1] for i in range(5)] == [1, 8, 1, 1, 1]:
            samples.append([batch[i][0] for i in range(5)])

    require(len(samples) >= 2, "no common measurement window with 1,8,1,1,1 runnable threads")
    values = [end - start for start, end in zip(samples[0], samples[-1])]
    require(min(values) > 0, f"a ready group stalled: {values}")
    shares = [100 * value / sum(values) for value in values]
    require(max(abs(x - y) for x, y in zip(shares, [50, 12.5, 12.5, 12.5, 12.5])) <= 3,
            f"CPU share exceeds three percentage points of deviation: {shares}")
    results = list(records("GROUP-TEST PASS "))
    games = sorted((row["pid"], row["threads"]) for row in results)
    require(games == [(1, 1), (2, 8), (3, 1), (4, 1), (5, 1)], f"missing application results: {games}")
    require(all(row.get("chunks", 0) >= row["threads"] for row in results), "missing completed compute chunks")

    if isa == "riscv64" and engine == "jit":
        # Each compute chunk ends in a clock syscall. Full TLB flushes
        # should track context switches and map changes, not clock reads.
        # Allow for both the root write and fence, plus startup and exit.
        count = re.search(r"data TLB flushes = (\d+)", log)
        require(count is not None, "missing JIT data TLB statistics")
        flushes = int(count[1])
        require(0 < flushes <= 4 * switches + 512, f"{flushes} TLB flushes for {switches} switches")

    # Include boot and teardown in the denominator. A faster kernel can
    # complete more useful work while executing fewer guest instructions.
    elapsed = re.search(r"host time\s+= (\d+) us", log)
    require(elapsed and int(elapsed[1]) > 0, "missing emulator run time")
    chunks = sum(row["chunks"] for row in results)
    cpu = ",".join(f"{value:.2f}" for value in shares)
    return f" cpu%={cpu} chunks={chunks} chunks_per_s={chunks * 1_000_000 / int(elapsed[1]):.1f}"


isa, engine, test, filename = sys.argv[1:5]
after_2038 = sys.argv[5:] == ["1"]
path = Path(filename)
log = re.sub(r"\x1b\[[0-9;]*m", "", path.read_text(errors="replace"))
require("disk: using NEMU_DISK_SNAPSHOT" in log, "copy-on-write disk not confirmed")
require(log.count("HIT GOOD TRAP") == 1 and "HIT BAD TRAP" not in log, "expected exactly one good trap")
require("system panic:" not in log and "TEST FAIL" not in log, "guest assertion failed")

for marker in MARKERS[test]:
    require(log.splitlines().count(marker) == 1, f"expected one {marker!r}")

if engine == "jit":
    require(re.search(r"JIT instructions = [1-9]\d*", log), "JIT executed no instructions")
elif isa != "riscv32e":
    require("disabled by NEMU_DISABLE_JIT=1" in log, "interpreter mode not confirmed")

atomics = re.search(r"atomics: native=(\d+) serial=(\d+)", log)
require(atomics, "missing atomic statistics")
native, serial = map(int, atomics.groups())
require(serial == 0, "unexpected software atomic fallback")
if test == "single-test":
    require(native == 0, "the single-thread workload performed an atomic operation")
else:
    require(native > 0, "no native host atomic operations")

summary = list(records("SCHED FINAL "))
require(len(summary) == 1 and summary[0]["switches"] > 0, "missing final scheduling statistics")

details = ""
if test == "single-test":
    results = list(records("SINGLE-TEST PASS "))
    scale = os.environ.get("SINGLE_TEST_SCALE", "1")
    require(len(results) == 1 and str(results[0].get("scale")) == scale, f"expected one single-test result at scale {scale}")
    times = [results[0].get(field, 0) for field in ("compute_us", "getpid_us", "heap_us", "file_us")]
    require(min(times) > 0, "single-process workload incomplete")
    details = f" scale={scale} workload_us={sum(times)}"
    threads = [(row["pid"], row["tid"]) for row in records("SCHED THREAD ")]
    require(threads == [(1, 1)], f"unexpected threads for single-process workload: {threads}")

if test == "wait-test":
    if after_2038:
        clocks = list(records("WAIT-TEST clock "))
        require(len(clocks) == 1 and clocks[0]["seconds"] > 2**31 - 1, "clock did not reach the time64 range")

    require(summary[0]["idle_us"] > 0, "idle thread never serviced a deadline")
    require(re.search(r"WAIT-TEST process capacity=[1-9]\d* twice", log), "process slot reuse not confirmed")
    threads = list(records("SCHED THREAD "))
    group = list(records("SCHED GROUP "))[-1]
    for counter in ("cpu_us", "dispatches", "blocks", "retries", "blocked_us", "ready_us"):
        require(sum(row[counter] for row in threads) == group[counter], f"group {counter} diverges from its threads")

    reclaim = {row["tid"] for row in records("WAIT-TEST reclaim ")}
    probes = [row for row in threads if row["pid"] == 1 and row["tid"] in reclaim]
    require(len(probes) == 6 and all(row["allocated_pages"] == row["released_pages"] > 0 for row in probes),
            f"thread stacks, TLS or page tables leaked: {probes}")
    require(len({row["allocated_pages"] for row in probes}) > 1, "no extra page table was allocated")

    # A futex wake completes the saved frame directly. Descriptor waits must
    # retry in their own address space to finish the transfer.
    futex = {row["tid"] for row in records("WAIT-TEST futex ")}
    sleepers = [row for row in threads if row["pid"] == 1 and row["tid"] in futex]
    require(len(sleepers) == 1 and sleepers[0]["blocks"] == 1 and sleepers[0]["retries"] == 0,
            f"futex wait should block once without restarting: {sleepers}")

    workers = [row for row in threads if row["pid"] == 1 and row["tid"] != 1 and row["tid"] not in reclaim | futex]
    require(len(workers) == 5 and all(row["blocks"] == 1 and row["retries"] == 1 for row in workers),
            f"blocked descriptors should be retried only on a wake: {workers}")

if test == "group-test":
    details = check_shares(summary[0]["switches"])

print(f"PASS {isa} {engine} {test}{details}")
