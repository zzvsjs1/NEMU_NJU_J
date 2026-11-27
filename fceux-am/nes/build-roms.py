#!/usr/bin/env python3

import argparse
import os
import tempfile
from pathlib import Path


def catalogue(roms):
    lines = ["#pragma once", "static const char *const rom_names[] = {"]
    for path in roms:
        # Preserve filename bytes even when they are not printable C source.
        name = "".join(chr(b) if 32 <= b < 127 and b not in b'"\\?'
                       else f"\\{b:03o}" for b in os.fsencode(path.stem))
        lines.append(f'    "{name}",')
    lines.extend(["    nullptr", "};",
                  "static const int rom_count = sizeof(rom_names) / sizeof(rom_names[0]) - 1;"])
    return lines


def embedded_images(roms):
    lines = ["#pragma once"]
    for index, path in enumerate(roms):
        data = path.read_bytes()
        lines.append(f'static const unsigned char rom_{index}[] = ""')
        for offset in range(0, len(data), 64):
            hexadecimal = data[offset:offset + 64].hex(" ").replace(" ", "\\x")
            lines.append(f'    "\\x{hexadecimal}"')
        lines.append(";")

    lines.append("static const struct { const unsigned char *data; int size; } rom_images[] = {")
    for index in range(len(roms)):
        # The terminating zero of the C literal is not part of the ROM.
        lines.append(f"    {{rom_{index}, sizeof(rom_{index}) - 1}},")
    lines.extend(["    {nullptr, 0}", "};"])
    return lines


def write_header(path, lines):
    content = ("\n".join(lines) + "\n").encode("ascii")
    if path.is_file() and path.read_bytes() == content:
        return

    path.parent.mkdir(exist_ok=True)
    # Parallel builds for different targets may share this generated directory.
    with tempfile.TemporaryDirectory(dir=path.parent) as directory:
        temporary = Path(directory) / path.name
        temporary.write_bytes(content)
        temporary.replace(path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--embed", action="store_true", help="generate the bare-metal ROM images")
    args = parser.parse_args()
    files = (path for path in Path("rom").glob("*.nes") if path.suffix == ".nes" and path.is_file())
    roms = sorted(files, key=lambda path: path.stem)
    if args.embed:
        write_header(Path("gen/roms.h"), embedded_images(roms))
    else:
        write_header(Path("gen/rom-catalogue.h"), catalogue(roms))
