"""Check the focus and audio measurements without a game disk."""

import contextlib
import io
import tempfile
import unittest
from pathlib import Path

import games


def sample_log():
    lines = ["disk: using NEMU_DISK_SNAPSHOT", "Guest timer requested at 250 Hz"]
    for tick, focus in enumerate([0, 0, 1, 1], start=1):
        lines.append(f"SCHED SAMPLE at_us={tick * 1000000} focus={focus}")
        lines.extend(f"SCHED GROUP group={group} cpu_us={tick * 1000}" for group in range(5))

    for i in range(1, 26):
        lines.append(f"GAMES INPUT group={i % 5} host_us={i * 10000}")
        lines.append(f"SCHED FOCUS group={i % 5} dispatch_us=800 host_us={i * 11000}")

    lines.extend(["[vga] frames=120 elapsed=4.000 s",
                  "[audio] elapsed=6 callbacks=100 underruns=20 unprimed=20 final=0",
                  "GAMES END keys=25",
                  "[audio] elapsed=1 callbacks=12 underruns=3 unprimed=2 final=1",
                  "JIT instructions = 100000"])
    return "\n".join(lines) + "\n"


class GamesReport(unittest.TestCase):
    def report(self, log):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "run.log"
            path.write_text(log)
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                games.report(path, 250)
            return output.getvalue()

    def test_includes_tail_and_excludes_unprimed_callbacks(self):
        result = self.report(sample_log())
        self.assertIn("input_p95_ms=24.00", result)
        self.assertIn("missed_callbacks=1/90", result)

    def test_rejects_incomplete_runs(self):
        log = sample_log()
        for old, new in [("keys=25", "keys=25\nHIT BAD TRAP"), ("keys=25", "keys=250"),
                         ("JIT instructions = 100000", "JIT instructions = 0"),
                         ("final=1", "final=0"), ("final=0", "final=1"),
                         ("callbacks=12", "callbacks=?"), ("unprimed=2 ", "unprimed=4 "),
                         ("frames=120", "frames=0"), ("elapsed=4.000", "elapsed=0.000")]:
            with self.subTest(change=new):
                with self.assertRaises(SystemExit):
                    self.report(log.replace(old, new))

    def test_rejects_wrong_group_even_if_both_markers_agree(self):
        with self.assertRaises(SystemExit):
            self.report(sample_log().replace("group=2 host_us", "group=3 host_us").replace("group=2 dispatch_us", "group=3 dispatch_us"))


if __name__ == "__main__":
    unittest.main()
