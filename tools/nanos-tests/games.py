"""Measure five real games with a private copy-on-write view of the supplied disk."""

import argparse
from contextlib import nullcontext
import math
import os
import re
import signal
import subprocess
import tempfile
import time
from pathlib import Path


def report(path, hz):
    log = path.read_text(errors="replace")
    if "disk: using NEMU_DISK_SNAPSHOT" not in log:
        raise SystemExit(f"{path}: copy-on-write disk not confirmed")

    if f"Guest timer requested at {hz} Hz" not in log or re.findall(r"^GAMES END keys=(.*)$", log, re.M) != ["25"]:
        raise SystemExit(f"{path}: timer or scripted shutdown not confirmed")

    if re.search(r"HIT BAD TRAP|nemu: .*?ABORT|system panic:|TEST FAIL", log):
        raise SystemExit(f"{path}: guest failure during the focus test")

    # Device switch to first dispatch is timed inside Nanos. The second number
    # includes SDL delivery, serial output and host pipe wake-up latency.
    events = re.findall(r"GAMES INPUT group=(\d+) host_us=(\d+)|SCHED FOCUS group=(\d+) dispatch_us=(\d+) host_us=(\d+)", log)
    dispatch = []
    delivery = []
    pending = None
    for key, start, focus, elapsed, end in events:
        if key and pending is None:
            # A matching key and dispatch alone cannot detect a skipped
            # game. Check the entire F2..F5,F1 cycle against the protocol.
            if int(key) != (len(dispatch) + 1) % 5:
                raise SystemExit(f"{path}: unexpected input group {key} at switch {len(dispatch) + 1}")

            pending = key, int(start)
        elif focus and pending and pending[0] == focus:
            dispatch.append(int(elapsed))
            delivery.append(int(end) - pending[1])
            pending = None
        else:
            raise SystemExit(f"{path}: missing focus transition before {key or focus}")

    if pending or len(dispatch) != 25 or min(delivery) < 0:
        raise SystemExit(f"{path}: expected 25 focus events, observed {len(dispatch)}")

    # Every group must accrue CPU time in a period when it has no focus.
    last = {}
    progressed = set()
    previous = None
    for sample in log.split("SCHED SAMPLE ")[1:]:
        selected = re.search(r"focus=(\d+)", sample.splitlines()[0]).group(1)
        for group, cpu in re.findall(r"SCHED GROUP group=(\d+) cpu_us=(\d+)", sample):
            if group in last and group != selected and group != previous and int(cpu) > last[group]:
                progressed.add(group)
            last[group] = int(cpu)

        previous = selected

    if progressed != set("01234"):
        raise SystemExit(f"{path}: incomplete background progress, observed {sorted(progressed)}")

    rates = re.findall(r"^\[vga\] frames=(\d+) elapsed=(\d+(?:\.\d+)?) s\b", log, re.M)
    audio = re.findall(r"^\[audio\] .*?callbacks=(\d+) .*?underruns=(\d+) .*?unprimed=(\d+) final=([01])$", log, re.M)
    jit = re.search(r"JIT instructions = ([1-9]\d*)", log)
    if not rates or not audio or not jit:
        raise SystemExit(f"{path}: need JIT statistics, VGA and a non-dummy NEMU audio device")

    if len(audio) != len(re.findall(r"^\[audio\] ", log, re.M)):
        raise SystemExit(f"{path}: malformed audio interval")

    if [row[-1] for row in audio] != ["0"] * (len(audio) - 1) + ["1"]:
        raise SystemExit(f"{path}: expected exactly one final audio interval at shutdown")

    frames = sum(int(f) for f, _ in rates)
    if not frames or any(float(t) <= 0 for _, t in rates) or len(rates) != len(re.findall(r"^\[vga\] ", log, re.M)):
        raise SystemExit(f"{path}: malformed VGA intervals or no frames")

    fps = frames / sum(float(t) for _, t in rates)
    for count, short, silent, _ in audio:
        if not 0 <= int(silent) <= int(short) <= int(count):
            raise SystemExit(f"{path}: inconsistent audio counters")

    callbacks, underruns, unprimed = (sum(int(row[index]) for row in audio) for index in range(3))
    if callbacks == unprimed:
        raise SystemExit(f"{path}: no PCM playback")

    # An empty callback before the first commit may belong to a game with
    # no audio at all. It cannot measure how well a running stream was fed.
    misses = (underruns - unprimed) / (callbacks - unprimed)

    def percentile(values, percent):
        return sorted(values)[math.ceil(percent * len(values) / 100) - 1] / 1000

    print(f"{path.stem} switches={len(dispatch)} dispatch_p95_ms={percentile(dispatch, 95):.2f} "
          f"dispatch_max_ms={max(dispatch) / 1000:.2f} input_p50_ms={percentile(delivery, 50):.2f} "
          f"input_p95_ms={percentile(delivery, 95):.2f} input_p99_ms={percentile(delivery, 99):.2f} "
          f"input_max_ms={max(delivery) / 1000:.2f} fps={fps:.2f} unprimed={unprimed / callbacks:.1%} "
          f"stream_underruns={misses:.2%} missed_callbacks={underruns - unprimed}/{callbacks - unprimed} "
          f"jit_instructions={jit.group(1)}", flush=True)


def measure(args, work, hz, trial):
    path = work / f"games-{hz}-{trial}.log"
    before = args.disk.stat()
    env = dict(os.environ, NAVY_HOME=str(work), SDL_AUDIODRIVER="dummy", SDL_VIDEODRIVER="dummy",
               NEMU_DISABLE_JIT="0", NEMU_SCHED_HZ=str(hz), NEMU_JIT_STATS="1", NEMU_AUDIO_STATS="1",
               NEMU_VGA_FPS="1", NEMU_DISK_SNAPSHOT=str(args.disk), NEMU_SDCARD="", NEMU_NET="off", NEMU_SLIRP="0")
    env.pop("NEMU_EXIT_AFTER_INSTR", None)
    command = ["timeout", "60", "env", f"LD_PRELOAD={work}/focus.so", args.nemu, "-b", args.kernel]
    with path.open("wb") as output, subprocess.Popen(command, cwd=work, env=env, stdout=subprocess.PIPE,
                                                     stderr=subprocess.STDOUT) as child:
        for line in child.stdout:
            if b"SCHED FOCUS " in line:
                line = line.rstrip() + f" host_us={time.monotonic_ns() // 1000}\n".encode()

            output.write(line)

    if child.returncode:
        raise SystemExit(f"{path}: NEMU exited with status {child.returncode}")

    # Reading the entire multi-gigabyte image merely to hash it would
    # populate the host page cache on every run. The smaller integration
    # disks get byte-for-byte digest checks in check-nanos-threads.sh.
    after = args.disk.stat()
    if not os.path.samestat(before, after) or before.st_size != after.st_size or before.st_mtime_ns != after.st_mtime_ns:
        raise SystemExit(f"{path}: snapshot backing image changed during the run")

    report(path, hz)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("nemu", type=Path)
    parser.add_argument("kernel", type=Path)
    parser.add_argument("disk", type=Path)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--hz", type=int, choices=[60, 125, 250], nargs="+", default=[60, 125, 250])
    args = parser.parse_args()
    args.nemu = args.nemu.resolve(strict=True)
    args.kernel = args.kernel.resolve(strict=True)
    args.disk = args.disk.resolve(strict=True)
    if args.runs < 1:
        parser.error("--runs must be positive")

    keep = os.environ.get("KEEP_TEST_ARTIFACTS") == "1"
    directory = nullcontext(tempfile.mkdtemp(prefix="games-check.")) if keep else tempfile.TemporaryDirectory(prefix="games-check.")
    with directory as name:
        work = Path(name).resolve()
        if keep:
            print(f"Keeping test files in {work}", flush=True)

        shim = Path(__file__).with_name("focus.c")
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fPIC", "-shared",
                        shim, "-o", work / "focus.so", "-ldl"], check=True)
        for trial in range(1, args.runs + 1):
            for hz in args.hz:
                measure(args, work, hz, trial)


def interrupted(signum, frame):
    # Unwind the temporary directory context on termination as on Ctrl-C.
    raise SystemExit(128 + signum)


if __name__ == "__main__":
    signal.signal(signal.SIGHUP, interrupted)
    signal.signal(signal.SIGTERM, interrupted)
    main()
