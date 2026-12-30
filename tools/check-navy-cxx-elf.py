#!/usr/bin/env python3
"""Validate static RV64 objects against the Navy C++ runtime."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
from typing import NamedTuple


class Section(NamedTuple):
    name: str
    kind: str
    address: str
    offset: str
    size: str
    flags: str
    alignment: str


def check(path: Path, *, pthread: bool = True) -> None:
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
        check_object(member, pthread=pthread)

    storage = "static TLS support" if pthread else "no TLS"
    print(f"PASS: RV64 soft-float, supported ISA and {storage}: {path.name}")


def check_tls(output: str, sections: list[Section], *, executable: bool, pthread: bool) -> None:
    # A custom name does not remove SHF_TLS. A linked program also needs a
    # single PT_TLS template from which the loader can initialise each thread.
    tls = [section for section in sections if "T" in section.flags]
    segments = re.findall(r"^\s*TLS\s+([^\n]+)", output, re.MULTILINE)

    if not pthread:
        if tls or segments:
            raise ValueError("legacy objects cannot contain TLS storage")
        return

    if any(int(section.alignment) > 4096 for section in tls):
        raise ValueError("TLS section alignment exceeds one page")

    if not executable:
        return

    if len(segments) != 1 or not tls:
        raise ValueError("expected a single static TLS template")

    fields = segments[0].split()
    offset, base, _, filesz, memsz = (int(field, 16) for field in fields[:5])
    alignment = int(fields[-1], 16) or 1
    if filesz > memsz or alignment > 4096 or alignment & (alignment - 1):
        raise ValueError("unsupported TLS template size or alignment")

    for name, kind, address, file_offset, size, _, align in tls:
        start = int(address, 16) - base
        length = int(size, 16)
        limit = memsz if kind == "NOBITS" else filesz
        if start < 0 or start + length > limit or int(align) > alignment:
            raise ValueError(f"section outside TLS template: {name}")
        # The kernel copies exactly filesz bytes, including any padding.
        # Every nonempty zero-fill section must start after the copied bytes.
        if kind == "NOBITS" and length and start < filesz:
            raise ValueError(f"TLS initialiser overlaps zero-fill section: {name}")
        if kind != "NOBITS" and int(file_offset, 16) - offset != start:
            raise ValueError(f"invalid TLS initialiser offset: {name}")


def check_object(output: str, *, pthread: bool = True) -> None:
    if re.findall(r"Class:\s+(\S+)", output) != ["ELF64"]:
        raise ValueError("expected exclusively ELF64 objects")

    if not re.search(r"Data:\s+2's complement, little endian", output):
        raise ValueError("expected little-endian objects")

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

        # GCC records both the A extension and its component extensions.
        allowed = "m|zicsr|zifencei|zmmul"
        if pthread:
            allowed += "|a|zaamo|zalrsc"

        for extension in parts[1:]:
            if not re.fullmatch(rf"(?:{allowed})\d+p\d+", extension):
                raise ValueError(f"unsupported extension: {extension}")

    raw_sections = re.findall(
        r"^\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+(\w+)\s+(\w+)\s+(\w+)"
        r"\s+\w+\s+([A-Za-z]*)\s+\d+\s+\d+\s+(\d+)\s*$",
        output, re.MULTILINE,
    )
    sections = [Section(*fields) for fields in raw_sections]
    object_type = re.findall(r"Type:\s+(\S+)", output)
    check_tls(output, sections, executable=object_type == ["EXEC"], pthread=pthread)

    if object_type not in (["REL"], ["EXEC"]):
        raise ValueError("the profile requires static objects or executables")

    if object_type == ["EXEC"]:
        if re.search(r"^\s*(?:INTERP|DYNAMIC)\s", output, re.MULTILINE):
            raise ValueError("the profile requires a static executable")

        section_names = {section.name for section in sections}

        for section in (".eh_frame", ".preinit_array"):
            if section not in section_names:
                raise ValueError(f"missing exception/startup metadata: {section}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--pthread", action="store_true", help="use the default threaded ABI")
    mode.add_argument("--legacy", action="store_true", help="inspect older RV64IM binaries without TLS")
    parser.add_argument("files", nargs="+", type=Path, metavar="ELF_OR_ARCHIVE")
    args = parser.parse_args()

    for argument in args.files:
        try:
            check(argument, pthread=not args.legacy)
        except (ValueError, subprocess.CalledProcessError) as error:
            sys.exit(f"{argument}: {error}")
