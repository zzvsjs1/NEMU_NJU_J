#!/usr/bin/env python3
"""Build a deterministic FAT32 disk image from a directory tree."""

from __future__ import annotations

import argparse
import math
import os
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import BinaryIO

if os.name == "posix":
    import fcntl


BYTES_PER_SECTOR = 512
FAT_ENTRIES_PER_SECTOR = BYTES_PER_SECTOR // 4
RESERVED_SECTORS = 32
FAT_COUNT = 2
ROOT_CLUSTER = 2
MIN_FAT32_CLUSTERS = 65525
MIB = 1024 * 1024
RUNTIME_FREE_BYTES = 64 * MIB
EOC = 0x0FFFFFFF


@dataclass
class Node:
    # Source path in fsimg.  Symlinked directories keep this link-side path so
    # the on-disk FAT name matches Navy's expected pathname.
    path: Path
    # Single path component stored in the parent directory entry.
    name: str
    # True for directories, false for regular files.  FAT32 has no symlink
    # entry type here because scan_tree() resolves build-time symlinks.
    is_dir: bool
    # Regular-file length in bytes.  Directory entries store zero here because
    # the FAT specification requires DIR_FileSize to be zero for directories.
    size: int = 0
    # Child nodes sorted by encoded byte name, giving deterministic directory
    # entry order independent of the host locale.
    children: list["Node"] = field(default_factory=list)
    # Every object gets a contiguous chain, so even multi-GiB files only
    # need the bounds of their allocation in memory.
    clusters: range = range(0)
    # Generated 11-byte short 8.3 alias stored in DIR_Name.
    short_name: bytes = b""
    # True when the real name cannot be represented exactly by short_name and
    # therefore needs one or more preceding long-file-name entries.
    needs_lfn: bool = False


def die(message: str) -> None:
    raise SystemExit(f"mkfat32.py: {message}")


def parse_size_mib(text: str) -> int:
    match = re.fullmatch(r"([0-9]{1,5})([MG])(?:IB)?", text.upper())
    if match:
        mib = int(match[1]) * (1024 if match[2] == "G" else 1)
        if 64 <= mib <= 32 * 1024:
            return mib

    raise argparse.ArgumentTypeError("expected a whole number with M, MiB, G or GiB suffix, from 64M to 32G")


def sectors_per_cluster(size_mib: int | None) -> int:
    # Keep one-sector clusters for existing automatic system images.
    # Larger cards use larger clusters to keep each FAT below 8 MiB.
    if size_mib is None or size_mib <= 128:
        return 1

    if size_mib <= 256:
        return 2

    if size_mib <= 512:
        return 4

    if size_mib <= 8 * 1024:
        return 8

    if size_mib <= 16 * 1024:
        return 16

    return 32


def fixed_fat_sectors(total_sectors: int, spc: int) -> int:
    # For F sectors per FAT, the available entries must cover both reserved
    # entries and floor((usable - FAT_COUNT * F) / spc) data clusters.
    # Solving that inequality gives the smallest integer F strictly greater
    # than (usable + spc) / (FAT_ENTRIES_PER_SECTOR * spc + FAT_COUNT).
    usable = total_sectors - RESERVED_SECTORS
    return (usable + spc) // (FAT_ENTRIES_PER_SECTOR * spc + FAT_COUNT) + 1


def path_sort_key(path: Path) -> bytes:
    # Sorting on encoded bytes keeps traversal independent from locale settings.
    return os.fsencode(path.name)


def validate_name(name: str) -> None:
    if name in ("", ".", ".."):
        die(f"unsupported name {name!r}")
    if any(ord(ch) < 0x20 or ch in '/\\:*?"<>|' for ch in name):
        die(f"unsupported FAT name {name!r}")
    try:
        name.encode("utf-16le")
    except UnicodeEncodeError:
        die(f"name {name!r} cannot be encoded as a FAT long filename")


def utf16_units(text: str) -> list[int]:
    data = text.encode("utf-16le")
    return [struct.unpack_from("<H", data, offset)[0] for offset in range(0, len(data), 2)]


def scan_tree(root: Path) -> Node:
    if not root.is_dir():
        die(f"{root} is not a directory")

    def resolve_existing(path: Path) -> Path:
        try:
            return path.resolve(strict=True)
        except FileNotFoundError:
            die(f"broken symbolic link: {path}")
        except RuntimeError:
            die(f"symbolic link loop: {path}")

    def scan(path: Path, ancestors: set[Path]) -> Node:
        validate_name(path.name)
        real_path = resolve_existing(path)

        if real_path.is_dir():
            if real_path in ancestors:
                die(f"directory symlink loop: {path}")
            # Build-time symlinks are metadata used to avoid copying large game
            # trees into fsimg.  FAT32 has no symlink entry type, so follow the
            # target while keeping the link name as the on-disk directory name.
            children = [scan(child, ancestors | {real_path}) for child in sorted(path.iterdir(), key=path_sort_key)]
            return Node(path=path, name=path.name, is_dir=True, children=children)

        if real_path.is_file():
            size = real_path.stat().st_size

            if size > 0xFFFFFFFF:
                die(f"file exceeds the FAT32 limit of 4 GiB minus one byte: {path}")

            return Node(path=path, name=path.name, is_dir=False, size=size)

        die(f"unsupported file type: {path}")

    root_real_path = resolve_existing(root)
    children = [scan(child, {root_real_path}) for child in sorted(root.iterdir(), key=path_sort_key)]
    return Node(path=root, name="", is_dir=True, children=children)


def cleaned_short_part(text: str) -> str:
    allowed = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%'-_@~`!(){}^#&")
    out = []

    for ch in text.upper():
        out.append(ch if ch in allowed else "_")
    return "".join(out)


def split_name(name: str) -> tuple[str, str]:
    if "." in name:
        base, ext = name.rsplit(".", 1)
    else:
        base, ext = name, ""
    return cleaned_short_part(base), cleaned_short_part(ext)


def render_short_name(short_name: bytes) -> str:
    base = short_name[:8].decode("ascii").rstrip()
    ext = short_name[8:].decode("ascii").rstrip()
    return f"{base}.{ext}" if ext else base


def short_alias(name: str, used: set[bytes]) -> bytes:
    base, ext = split_name(name)
    base = base or "_"
    ext = ext[:3]

    if len(base) <= 8:
        candidate = f"{base:<8}{ext:<3}".encode("ascii")
        if candidate not in used:
            used.add(candidate)
            return candidate

    for index in range(1, 1000000):
        suffix = f"~{index}"
        prefix = base[: 8 - len(suffix)] or "_"
        candidate = f"{prefix + suffix:<8}{ext:<3}".encode("ascii")
        if candidate not in used:
            used.add(candidate)
            return candidate

    die(f"could not allocate short alias for {name!r}")


def assign_short_names(directory: Node) -> None:
    used: set[bytes] = set()

    for child in directory.children:
        child.short_name = short_alias(child.name, used)
        child.needs_lfn = child.name != render_short_name(child.short_name)
        if child.is_dir:
            assign_short_names(child)


def lfn_entry_count(name: str) -> int:
    return (len(utf16_units(name)) + 12) // 13


def directory_entry_count(node: Node, is_root: bool) -> int:
    entries = 0 if is_root else 2

    for child in node.children:
        entries += 1 + (lfn_entry_count(child.name) if child.needs_lfn else 0)
    return entries


def allocate_clusters(root: Node, cluster_size: int) -> int:
    next_cluster = ROOT_CLUSTER

    def walk(node: Node) -> None:
        nonlocal next_cluster

        if node.is_dir:
            count = max(1, math.ceil(directory_entry_count(node, node is root) * 32 / cluster_size))
        else:
            count = math.ceil(node.size / cluster_size)

        node.clusters = range(next_cluster, next_cluster + count)
        next_cluster += count

        for child in node.children:
            walk(child)

    walk(root)
    return next_cluster


def lfn_checksum(short_name: bytes) -> int:
    total = 0

    for byte in short_name:
        total = (((total & 1) << 7) + (total >> 1) + byte) & 0xFF
    return total


def make_lfn_entries(name: str, short_name: bytes) -> bytes:
    checksum = lfn_checksum(short_name)
    chars = utf16_units(name)
    chunks = [chars[i : i + 13] for i in range(0, len(chars), 13)]
    out = bytearray()

    # FAT stores LFN slots immediately before the short entry, with the final
    # name chunk first on disk. Each slot carries the same short-name checksum.
    for disk_index, chunk in reversed(list(enumerate(chunks, start=1))):
        units = chunk + [0x0000] + [0xFFFF] * 13
        units = units[:13]
        entry = bytearray(32)
        entry[0] = disk_index | (0x40 if disk_index == len(chunks) else 0)
        entry[11] = 0x0F
        entry[12] = 0
        entry[13] = checksum
        entry[26:28] = b"\x00\x00"

        for i, unit in enumerate(units[:5]):
            struct.pack_into("<H", entry, 1 + i * 2, unit)
        for i, unit in enumerate(units[5:11]):
            struct.pack_into("<H", entry, 14 + i * 2, unit)
        for i, unit in enumerate(units[11:13]):
            struct.pack_into("<H", entry, 28 + i * 2, unit)
        out.extend(entry)

    return bytes(out)


def first_cluster(node: Node) -> int:
    return node.clusters[0] if node.clusters else 0


def short_entry(short_name: bytes, attr: int, cluster: int, size: int) -> bytes:
    entry = bytearray(32)
    entry[:11] = short_name
    entry[11] = attr
    struct.pack_into("<H", entry, 20, (cluster >> 16) & 0xFFFF)
    struct.pack_into("<H", entry, 26, cluster & 0xFFFF)
    struct.pack_into("<I", entry, 28, size)
    return bytes(entry)


def dot_short_name(name: str) -> bytes:
    return f"{name:<11}".encode("ascii")


def serialise_directory(node: Node, parent: Node | None, cluster_size: int) -> bytes:
    out = bytearray()

    if parent is not None:
        # FAT represents the root directory as cluster 0 in a root child's
        # ".." entry, while nested directories point to their real parent.
        parent_cluster = 0 if parent.name == "" else first_cluster(parent)
        out.extend(short_entry(dot_short_name("."), 0x10, first_cluster(node), 0))
        out.extend(short_entry(dot_short_name(".."), 0x10, parent_cluster, 0))

    for child in node.children:
        if child.needs_lfn:
            out.extend(make_lfn_entries(child.name, child.short_name))
        attr = 0x10 if child.is_dir else 0x20
        size = 0 if child.is_dir else child.size
        out.extend(short_entry(child.short_name, attr, first_cluster(child), size))

    capacity = len(node.clusters) * cluster_size
    if len(out) > capacity:
        die(f"directory {node.path} grew beyond its allocated clusters")
    return bytes(out)


def build_boot_sector(total_sectors: int, fat_size_sectors: int, spc: int) -> bytes:
    sector = bytearray(BYTES_PER_SECTOR)
    sector[0:3] = b"\xeb\x58\x90"
    sector[3:11] = b"NEMUFS  "
    struct.pack_into("<H", sector, 11, BYTES_PER_SECTOR)
    sector[13] = spc
    struct.pack_into("<H", sector, 14, RESERVED_SECTORS)
    sector[16] = FAT_COUNT
    struct.pack_into("<H", sector, 17, 0)
    struct.pack_into("<H", sector, 19, 0)
    sector[21] = 0xF8
    struct.pack_into("<H", sector, 22, 0)
    struct.pack_into("<H", sector, 24, 32)
    struct.pack_into("<H", sector, 26, 64)
    struct.pack_into("<I", sector, 28, 0)
    struct.pack_into("<I", sector, 32, total_sectors)
    struct.pack_into("<I", sector, 36, fat_size_sectors)
    struct.pack_into("<H", sector, 40, 0)
    struct.pack_into("<H", sector, 42, 0)
    struct.pack_into("<I", sector, 44, ROOT_CLUSTER)
    struct.pack_into("<H", sector, 48, 1)
    struct.pack_into("<H", sector, 50, 6)
    sector[64] = 0x80
    sector[66] = 0x29
    struct.pack_into("<I", sector, 67, 0x4E454D55)
    sector[71:82] = b"NO NAME    "
    sector[82:90] = b"FAT32   "
    sector[510:512] = b"\x55\xaa"
    return bytes(sector)


def build_fsinfo(free_clusters: int, next_free: int) -> bytes:
    sector = bytearray(BYTES_PER_SECTOR)
    struct.pack_into("<I", sector, 0, 0x41615252)
    struct.pack_into("<I", sector, 484, 0x61417272)
    struct.pack_into("<I", sector, 488, free_clusters)
    struct.pack_into("<I", sector, 492, next_free)
    struct.pack_into("<I", sector, 508, 0xAA550000)
    return bytes(sector)


def build_fat(root: Node, next_free: int) -> bytearray:
    # The output starts as a sparse zeroed image. Only allocated entries
    # need to be materialised in either FAT.
    fat = bytearray(next_free * 4)
    struct.pack_into("<I", fat, 0, 0x0FFFFFF8)
    struct.pack_into("<I", fat, 4, EOC)

    def mark_chain(node: Node) -> None:
        for cluster in node.clusters:
            value = cluster + 1 if cluster + 1 < node.clusters.stop else EOC
            struct.pack_into("<I", fat, cluster * 4, value)

        for child in node.children:
            mark_chain(child)

    mark_chain(root)
    return fat


def sector_offset(sector: int) -> int:
    return sector * BYTES_PER_SECTOR


def write_file(image: BinaryIO, node: Node) -> None:
    # Bound each copy by the size used for allocation, even if a source
    # changes while packing. Fully zero chunks can remain sparse.
    with node.path.open("rb") as src:
        remaining = node.size

        while remaining:
            chunk = src.read(min(remaining, MIB))

            if not chunk:
                die(f"file shrank while packing: {node.path}")

            if chunk.count(0) == len(chunk):
                image.seek(len(chunk), os.SEEK_CUR)
            else:
                image.write(chunk)

            remaining -= len(chunk)

        if src.read(1):
            die(f"file grew while packing: {node.path}")


def write_image(root: Node, output: Path, size_mib: int | None = None) -> None:
    spc = sectors_per_cluster(size_mib)
    cluster_size = spc * BYTES_PER_SECTOR
    next_free = allocate_clusters(root, cluster_size)
    used_clusters = next_free - ROOT_CLUSTER

    if size_mib is None:
        # Keep writable space for runtime state such as ONScripter saves.
        runtime_free_clusters = math.ceil(RUNTIME_FREE_BYTES / cluster_size)
        data_clusters = max(MIN_FAT32_CLUSTERS, used_clusters + runtime_free_clusters)
        fat_size_sectors = math.ceil((data_clusters + 2) / FAT_ENTRIES_PER_SECTOR)
        total_sectors = RESERVED_SECTORS + FAT_COUNT * fat_size_sectors + data_clusters * spc
    else:
        total_sectors = size_mib * MIB // BYTES_PER_SECTOR
        fat_size_sectors = fixed_fat_sectors(total_sectors, spc)
        data_clusters = (total_sectors - RESERVED_SECTORS - FAT_COUNT * fat_size_sectors) // spc

        if used_clusters > data_clusters:
            die(f"source does not fit in {size_mib} MiB: needs {used_clusters} clusters, only {data_clusters} available")

    first_data_sector = RESERVED_SECTORS + FAT_COUNT * fat_size_sectors
    free_clusters = data_clusters - used_clusters

    fat = build_fat(root, next_free)
    boot = build_boot_sector(total_sectors, fat_size_sectors, spc)
    fsinfo = build_fsinfo(free_clusters, next_free if free_clusters else 0xFFFFFFFF)

    output.parent.mkdir(parents=True, exist_ok=True)

    # Opening with O_TRUNC would destroy the previous image before checking
    # whether NEMU is still using it. Hold the lock through the final flush.
    with os.fdopen(os.open(output, os.O_WRONLY | os.O_CREAT, 0o666), "wb") as image:
        if os.name == "posix":
            try:
                fcntl.flock(image, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                die(f"image is in use: {output}")

        image.truncate(0)
        image.truncate(total_sectors * BYTES_PER_SECTOR)
        image.seek(0)
        image.write(boot)
        image.seek(sector_offset(1))
        image.write(fsinfo)
        image.seek(sector_offset(6))
        image.write(boot)
        image.seek(sector_offset(7))
        image.write(fsinfo)

        for fat_index in range(FAT_COUNT):
            image.seek(sector_offset(RESERVED_SECTORS + fat_index * fat_size_sectors))
            image.write(fat)

        def write_node(node: Node, parent: Node | None) -> None:
            if not node.clusters:
                return

            # All chains are contiguous. Padding at the end of an allocation
            # already reads as zero after truncating the new image.
            image.seek(sector_offset(first_data_sector) + (first_cluster(node) - ROOT_CLUSTER) * cluster_size)

            if not node.is_dir:
                write_file(image, node)
                return

            image.write(serialise_directory(node, parent, cluster_size))

            for child in node.children:
                write_node(child, node)

        write_node(root, None)


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Build a deterministic FAT32 image")
    parser.add_argument(
        "--size", type=parse_size_mib, metavar="SIZE",
        help="exact capacity, 64M to 32G (M/MiB or G/GiB). Omit for automatic sizing with 64 MiB free",
    )
    parser.add_argument("fsroot", type=Path)
    parser.add_argument("image", type=Path)
    args = parser.parse_args(argv)

    root = scan_tree(args.fsroot)
    assign_short_names(root)
    write_image(root, args.image, args.size)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
