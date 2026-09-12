#!/usr/bin/env python3
"""Reject foreign ABI, ISA extensions and TLS in the single-thread RV64 profile."""

import os
from pathlib import Path
import re
import subprocess
import sys


def check(path: Path) -> None:
    prefix = os.environ.get("CROSS_COMPILE", "riscv64-unknown-elf-")
    output = subprocess.check_output(
        [prefix + "readelf", "-W", "-h", "-A", "-S", "-l", str(path)],
        text=True,
        stderr=subprocess.STDOUT,
        env={**os.environ, "LC_ALL": "C"},
    )

    # readelf emits an ELF header for every archive member. Validate each one
    # independently: a valid member must not conceal another with no ISA tag.
    objects = re.split(r"^ELF Header:", output, flags=re.MULTILINE)[1:]

    if not objects:
        raise ValueError("no ELF objects found")

    for member in objects:
        check_object(member)

    print(f"PASS: RV64 soft-float, supported ISA and no TLS: {path.name}")


def check_object(output: str) -> None:
    if re.findall(r"Class:\s+(\S+)", output) != ["ELF64"]:
        raise ValueError("expected exclusively ELF64 objects")

    if re.findall(r"Machine:\s+([^\n]+)", output) != ["RISC-V"]:
        raise ValueError("found a non-RISC-V object")

    flags = re.findall(r"Flags:\s+(0x[0-9a-fA-F]+)", output)

    if len(flags) != 1 or int(flags[0], 16) != 0:
        raise ValueError("found compressed, embedded or non-soft-float ABI flags")

    architectures = re.findall(r'Tag_RISCV_arch:\s+"([^"]+)"', output)

    if len(architectures) != 1:
        raise ValueError("missing or ambiguous RISC-V architecture metadata")

    for architecture in architectures:
        parts = architecture.split("_")

        if not re.fullmatch(r"rv64i\d+p\d+", parts[0]):
            raise ValueError(f"unexpected base ISA: {architecture}")

        for extension in parts[1:]:
            if not re.fullmatch(r"(?:m|zicsr|zifencei|zmmul)\d+p\d+", extension):
                raise ValueError(f"unsupported extension: {extension}")

    # SHF_TLS is authoritative even when a library chooses a nonstandard
    # section name. Also reject executable TLS segments before checking type.
    sections = re.findall(
        r"^\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+[0-9a-fA-F]+\s+[0-9a-fA-F]+"
        r"\s+[0-9a-fA-F]+\s+[0-9a-fA-F]+\s+([A-Za-z]*)\s+\d+\s+\d+\s+\d+\s*$",
        output, re.MULTILINE,
    )

    if any("T" in flags for _, flags in sections) or re.search(r"^\s*TLS\s", output, re.MULTILINE):
        raise ValueError("TLS storage requires an unsupported thread runtime")

    object_type = re.findall(r"Type:\s+(\S+)", output)

    if object_type not in (["REL"], ["EXEC"]):
        raise ValueError("the profile requires static objects or executables")

    if object_type == ["EXEC"]:
        if re.search(r"^\s*(?:INTERP|DYNAMIC)\s", output, re.MULTILINE):
            raise ValueError("the profile requires a static executable")

        section_names = {name for name, _ in sections}

        for section in (".eh_frame", ".preinit_array"):
            if section not in section_names:
                raise ValueError(f"missing exception/startup metadata: {section}")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: check-navy-cxx-elf.py ELF_OR_ARCHIVE [...]")

    for argument in sys.argv[1:]:
        try:
            check(Path(argument))
        except (ValueError, subprocess.CalledProcessError) as error:
            sys.exit(f"{argument}: {error}")
