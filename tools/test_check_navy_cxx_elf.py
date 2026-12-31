#!/usr/bin/env python3
"""Exercise the ABI checker with real compiler and binutils output."""

import contextlib
import importlib.util
import io
import os
from pathlib import Path
import subprocess
import sys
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

    def compile(self, name, source, arch="rv64im_zicsr_zifencei", extra=(), *, abi="lp64"):
        path = self.directory / name
        subprocess.run(
            [self.prefix + "gcc", "-std=gnu17", "-march=" + arch, "-mabi=" + abi,
             *extra, "-c", "-x", "c", "-", "-o", str(path)],
            input=source, text=True, check=True, capture_output=True,
        )
        return path

    def check(self, path, **options):
        with contextlib.redirect_stdout(io.StringIO()):
            checker.check(path, **options)

    def executable(self, *, threaded=True, arch="rv64ima_zicsr_zifencei", abi="lp64"):
        source = """
            STORAGE int value = 1;
            _Alignas(64) STORAGE int zero;
            void _start(void) { ++value; ++zero; }
            __attribute__((section(".preinit_array"))) void (*preinit)(void) = _start;
        """
        path = self.directory / ("threaded.elf" if threaded else "legacy.elf")

        if not threaded:
            arch = "rv64im_zicsr_zifencei"

        storage = "_Thread_local" if threaded else ""
        subprocess.run(
            [self.prefix + "gcc", f"-march={arch}", f"-mabi={abi}", f"-DSTORAGE={storage}",
             "-nostdlib", "-funwind-tables", "-static", "-x", "c", "-", "-o", str(path)],
            input=source, text=True, check=True, capture_output=True,
        )
        return path

    def test_default_and_pthread_alias_require_static_tls(self):
        threaded = self.executable()
        legacy = self.executable(threaded=False)
        command = [sys.executable, checker.__file__]

        for flags in ([], ["--pthread"]):
            with self.subTest(flags=flags):
                subprocess.run([*command, *flags, threaded], check=True, capture_output=True)
                result = subprocess.run([*command, *flags, legacy], capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("static TLS template", result.stderr)

        subprocess.run([*command, "--legacy", legacy], check=True, capture_output=True)

    def test_rv32_executables_require_matching_abi(self):
        for isa, arch, abi, other in (
            ("riscv32", "rv32ima_zicsr", "ilp32", "riscv32e"),
            ("riscv32e", "rv32ema_zicsr", "ilp32e", "riscv32"),
        ):
            with self.subTest(isa=isa):
                path = self.executable(arch=arch, abi=abi)
                subprocess.run(
                    [sys.executable, checker.__file__, "--isa", isa, path],
                    check=True, capture_output=True,
                )
                with self.assertRaisesRegex(ValueError, "ELF64"):
                    self.check(path)
                with self.assertRaisesRegex(ValueError, "ABI flags"):
                    self.check(path, isa=other)
                with self.assertRaisesRegex(ValueError, "legacy"):
                    self.check(path, isa=isa, pthread=False)

    def test_rv32_base_must_match_even_with_matching_flags(self):
        path = self.compile("base.o", "int value;", "rv32ima_zicsr", abi="ilp32")
        # Set EF_RISCV_RVE without changing the independent architecture tag.
        image = bytearray(path.read_bytes())
        image[36:40] = (0x8).to_bytes(4, "little")
        path.write_bytes(image)
        with self.assertRaisesRegex(ValueError, "base ISA"):
            self.check(path, isa="riscv32e")

    def test_rv32_rejects_hardware_float_and_unsupported_extensions(self):
        for abi, reason in (("ilp32f", "ABI flags"), ("ilp32", "unsupported extension")):
            with self.subTest(abi=abi):
                path = self.compile("float.o", "int value;", "rv32imaf_zicsr", abi=abi)
                with self.assertRaisesRegex(ValueError, reason):
                    self.check(path, isa="riscv32")

    def test_accepts_tls_and_a_extension(self):
        path = self.compile("tls.o", "__thread int value = 1;", "rv64ima_zicsr_zifencei")
        self.check(path)

    def test_pthread_still_rejects_unsupported_extensions(self):
        path = self.compile("float.o", "int value;", "rv64imaf")
        with self.assertRaisesRegex(ValueError, "unsupported extension"):
            self.check(path, pthread=True)

    def test_rejects_big_endian(self):
        path = self.compile("big.o", "int value;", extra=("-mbig-endian",))
        for threaded in (False, True):
            with self.subTest(pthread=threaded), self.assertRaisesRegex(ValueError, "little-endian"):
                self.check(path, pthread=threaded)

    def test_pthread_rejects_tls_alignment_larger_than_page(self):
        path = self.compile("oversized.o", "_Alignas(8192) _Thread_local int value = 7;")
        with self.assertRaisesRegex(ValueError, "TLS"):
            self.check(path, pthread=True)

    def tls_image(self):
        path = self.executable()
        image = path.read_bytes()
        start = int.from_bytes(image[32:40], "little")
        size = int.from_bytes(image[54:56], "little")
        count = int.from_bytes(image[56:58], "little")
        tls = next(
            i for i in range(start, start + size * count, size)
            if int.from_bytes(image[i:i + 4], "little") == 7
        )
        return path, image, tls

    def test_tls_copy_stops_before_zero_fill(self):
        path, image, tls = self.tls_image()
        filesz = int.from_bytes(image[tls + 32:tls + 40], "little")
        memsz = int.from_bytes(image[tls + 40:tls + 48], "little")

        # The only .tbss object is the final four-byte int. Its alignment
        # leaves padding that the loader may copy or initialise with zeroes.
        zero_start = memsz - 4
        self.assertLess(filesz, zero_start)
        for length in (zero_start, zero_start + 1, memsz):
            with self.subTest(filesz=length):
                altered = bytearray(image)
                altered[tls + 32:tls + 40] = length.to_bytes(8, "little")
                path.write_bytes(altered)
                if length == zero_start:
                    self.check(path, pthread=True)
                else:
                    with self.assertRaisesRegex(ValueError, "TLS"):
                        self.check(path, pthread=True)

    def test_pthread_rejects_broken_tls_program_header(self):
        # Modify only the ELF64 TLS program header. The original sections
        # still advertise valid thread storage, which the loader cannot use.
        path, image, tls = self.tls_image()

        for offset, width, value in ((0, 4, 0), (40, 8, 1), (48, 8, 3), (48, 8, 8192)):
            with self.subTest(offset=offset, value=value):
                altered = bytearray(image)
                altered[tls + offset:tls + offset + width] = value.to_bytes(width, "little")
                path.write_bytes(altered)
                with self.assertRaisesRegex(ValueError, "TLS"):
                    self.check(path, pthread=True)

    def test_accepts_matching_object(self):
        self.check(self.compile("valid.o", "int value(void) { return 23; }"))

    def test_legacy_rejects_a_extension(self):
        path = self.compile("atomic.o", "int value(void) { return 23; }", "rv64ima")

        with self.assertRaisesRegex(ValueError, "unsupported extension"):
            self.check(path, pthread=False)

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

    def test_legacy_rejects_tls_with_custom_section_name(self):
        path = self.compile(
            "threaded.o", '__thread int value __attribute__((section(".hidden_threads")));'
        )

        with self.assertRaisesRegex(ValueError, "TLS"):
            self.check(path, pthread=False)


if __name__ == "__main__":
    unittest.main()
