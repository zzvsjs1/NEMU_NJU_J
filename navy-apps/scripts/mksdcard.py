#!/usr/bin/env python3
"""Create a new FAT32 card using NEMU's saved menuconfig settings."""

import argparse
import json
import os
import tempfile
from pathlib import Path

import mkfat32


def create_card(config: Path) -> None:
    # Read the quoted string directly. Make treats a literal '#' in a path
    # as a comment and can also expand '$' before passing it to a recipe.
    settings = dict(line.split("=", 1) for line in config.read_text().splitlines() if line.startswith("CONFIG_SDCARD_"))
    path = os.environ.get("NEMU_SDCARD")
    if path is None:
        path = json.loads(settings.get("CONFIG_SDCARD_IMG_PATH", '""'))

    if not isinstance(path, str) or not path:
        raise SystemExit("Set the SD card image path in menuconfig or NEMU_SDCARD.")

    output = Path(path)
    if output.exists() or output.is_symlink():
        raise SystemExit(f"Refusing to replace existing image {output}")

    size_mib = None
    if settings.get("CONFIG_SDCARD_FIXED_SIZE") == "y":
        size_mib = mkfat32.parse_size_mib(settings.get("CONFIG_SDCARD_SIZE_MIB", "") + "M")

    source = os.environ.get("SDCARD_SRC")
    if source:
        root = mkfat32.scan_tree(Path(source))
        mkfat32.assign_short_names(root)
    else:
        root = mkfat32.Node(path=output.parent, name="", is_dir=True)

    # Build beside the destination, then publish the complete image in one
    # step. A concurrent creator wins safely, even after the check above.
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as work:
        image = Path(work) / "card.img"
        mkfat32.write_image(root, image, size_mib)
        os.link(image, output)

    print(f"Created FAT32 SD card {output} ({output.stat().st_size} bytes)")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("config", type=Path, help="NEMU include/config/auto.conf")
    try:
        create_card(parser.parse_args().config)
    except (OSError, ValueError, argparse.ArgumentTypeError) as error:
        parser.exit(1, f"Cannot create SD card image: {error}\n")
