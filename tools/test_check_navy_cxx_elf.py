#!/usr/bin/env python3
"""Exercise the ABI checker with real compiler and binutils output."""

import contextlib
import importlib.util
import io
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


spec = importlib.util.spec_from_file_location(
    "navy_cxx_elf", Path(__file__).with_name("check-navy-cxx-elf.py")
)
checker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(checker)


class ElfChecks(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="navy-cxx-elf-")
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.prefix = os.environ.get("CROSS_COMPILE", "riscv64-unknown-elf-")

    def compile(self, name, source, arch="rv64im_zicsr_zifencei"):
        path = self.directory / name
        subprocess.run(
            [self.prefix + "gcc", "-std=gnu17", "-march=" + arch, "-mabi=lp64",
             "-c", "-x", "c", "-", "-o", str(path)],
            input=source, text=True, check=True, capture_output=True,
        )
        return path

    def check(self, path):
        with contextlib.redirect_stdout(io.StringIO()):
            checker.check(path)

    def test_accepts_matching_object(self):
        self.check(self.compile("valid.o", "int value(void) { return 23; }"))

    def test_rejects_unsupported_extension_with_soft_float_flags(self):
        path = self.compile("atomic.o", "int value(void) { return 23; }", "rv64ima")

        with self.assertRaisesRegex(ValueError, "unsupported extension"):
            self.check(path)

    def test_rejects_missing_attributes_in_one_archive_member(self):
        valid = self.compile("valid.o", "int valid(void) { return 23; }")
        stripped = self.compile("stripped.o", "int stripped(void) { return 24; }")
        subprocess.run(
            [self.prefix + "objcopy", "--remove-section=.riscv.attributes", str(stripped)],
            check=True, capture_output=True,
        )
        archive = self.directory / "mixed.a"
        subprocess.run(
            [self.prefix + "ar", "rcs", str(archive), str(valid), str(stripped)],
            check=True, capture_output=True,
        )

        # One valid member must not conceal a second member with no ISA record.
        with self.assertRaisesRegex(ValueError, "architecture metadata"):
            self.check(archive)

    def test_rejects_tls_with_custom_section_name(self):
        path = self.compile(
            "threaded.o", '__thread int value __attribute__((section(".hidden_threads")));'
        )

        with self.assertRaisesRegex(ValueError, "TLS"):
            self.check(path)


if __name__ == "__main__":
    unittest.main()
