#!/usr/bin/env bash
set -euo pipefail

# Exercise the real guest filesystem without rebuilding the user's installation
# or replacing its NEMU configuration. Only the compiler caches are shared.
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
unset ISA ARCH NAVY_RUNTIME NEMU_DISK_SNAPSHOT NEMU_SDCARD NEMU_SDCARD_MODE SDCARD_SRC
isa=${1:-riscv64}
emulator_isa=$isa
case "$isa" in
    riscv64) preset=riscv64-am-headless_defconfig ;;
    riscv32) preset=riscv32-am-headless-jit_defconfig ;;
    riscv32e) preset=riscv32e-am-headless_defconfig; emulator_isa=riscv32 ;;
    x86) preset=x86-am_defconfig ;;
    mips32) preset=mips32-am-headless_defconfig ;;
    *) printf 'Unsupported ISA %s\n' "$isa" >&2; exit 2 ;;
esac

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
export AM_HOME="$root/abstract-machine" NAVY_HOME="$root/navy-apps" NEMU_HOME="$work/nemu"
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
mkdir -p "$NEMU_HOME" "$work/kernel/build" "$work/root/bin" "$work/build" "$work/card/music" "$work/card/empty"
ln -s "$AM_HOME" "$work/abstract-machine"
ln -s "$root"/nemu/{Makefile,Kconfig,configs,scripts,src,tools} "$NEMU_HOME/"
cp -a nemu/include "$NEMU_HOME/"
ln -s "$root"/nanos-lite/{Makefile,resources,include} "$work/kernel/"
cp -a nanos-lite/src "$work/kernel/"
ln -sfn "$NAVY_HOME/libs/libos/src/syscall.h" "$work/kernel/src/syscall.h"
ln -s "$work/build/ramdisk.img" "$work/kernel/build/ramdisk.img"

make -s -C "$NEMU_HOME" "$preset"
make -s -C "$NEMU_HOME" -j"${JOBS:-4}" SC55_PREPARED=0 SCEMU_PREPARED=0 app
make -s -C navy-apps/tests/sdcard-test -j"${JOBS:-4}" ISA="$isa"
cp "navy-apps/tests/sdcard-test/build/sdcard-test-$isa" "$work/root/bin/sdcard-test"
python3 navy-apps/scripts/mkfat32.py "$work/root" "$work/build/ramdisk.img"
make -s -C "$work/kernel" -j"${JOBS:-4}" ARCH="$isa-nemu" NANOS_INIT=sdcard-test FS_MODE=fat32 image

check_boot() (
    local expected=$1
    if [[ $# == 2 ]]; then
        export NEMU_SDCARD=$2
    fi
    if ! NAVY_HOME="$work" timeout 60s "$NEMU_HOME/build/$emulator_isa-nemu-interpreter" -b \
        "$work/kernel/build/nanos-lite-$isa-nemu.bin" >"$work/run.log" 2>&1 ||
        ! grep -qF "SDCARD_TEST: $expected" "$work/run.log" || ! grep -qF 'HIT GOOD TRAP' "$work/run.log"; then
        cat "$work/run.log" >&2
        exit 1
    fi
    printf 'PASS %s %s (%s)\n' "$isa" "$expected" "${NEMU_SDCARD-configured image}"
)

python3 - "$work/card/music/Test Track.bin" <<'PY'
from pathlib import Path
import sys
Path(sys.argv[1]).write_bytes(bytes(i % 251 for i in range(1537)))
PY
NEMU_SDCARD="$work/card.img" make -s -C "$NEMU_HOME" sdcard-image SDCARD_SRC="$work/card"
head -c 512 "$work/card.img" > "$work/truncated.img"
check_boot absent ''
check_boot absent "$work/truncated.img"
ln "$work/build/ramdisk.img" "$work/alias.img"
NEMU_SDCARD_MODE=rw check_boot absent "$work/alias.img"

touch "$work/root/expect-card"
python3 navy-apps/scripts/mkfat32.py "$work/root" "$work/build/ramdisk.img"
sha256sum "$work/card.img" > "$work/card.sha256"
check_boot mounted "$work/card.img"
sha256sum --check "$work/card.sha256"

touch "$work/root/expect-rw"
for size in 64M 32G; do
    python3 navy-apps/scripts/mkfat32.py --size "$size" "$work/card" "$work/$size.img"
    python3 navy-apps/scripts/mkfat32.py "$work/root" "$work/build/ramdisk.img"

    if [[ $size == 32G ]]; then
        # Place the root and the next allocations above 4 GiB so the host
        # can check both directory and file writes at large offsets.
        python3 - "$work/$size.img" <<'PY'
import struct
import sys

with open(sys.argv[1], 'r+b') as image:
    boot = image.read(512)
    spc = boot[13]
    reserved = int.from_bytes(boot[14:16], 'little')
    fats = boot[16]
    total, fat_size = struct.unpack_from('<II', boot, 32)
    first = reserved + fats * fat_size
    new_root = (total - first) // spc - 12
    assert int.from_bytes(boot[44:48], 'little') == 2 and total * 512 == 32 << 30
    image.seek(first * 512)
    root = image.read(spc * 512)
    image.seek((first + (new_root - 2) * spc) * 512)
    image.write(root)
    for index in range(fats):
        fat = (reserved + index * fat_size) * 512
        image.seek(fat + 8)
        eoc = image.read(4)
        assert int.from_bytes(eoc, 'little') >= 0x0ffffff8
        image.seek(fat + 8)
        image.write(bytes(4))
        image.seek(fat + new_root * 4)
        image.write(eoc)
    fsinfo, backup = struct.unpack_from('<HH', boot, 48)
    for sector in (0, backup):
        image.seek(sector * 512 + 44)
        image.write(struct.pack('<I', new_root))
        # New chains start at the FSInfo hint, independently of the parent.
        image.seek((sector + fsinfo) * 512 + 492)
        image.write(struct.pack('<I', new_root + 1))
PY
    fi

    NEMU_SDCARD_MODE=rw check_boot writable "$work/$size.img"
    check_boot persisted "$work/$size.img"
    if command -v fsck.fat >/dev/null; then
        fsck.fat -n "$work/$size.img"
    fi
    if [[ $size == 32G ]]; then
        # A guest could read back its own wrapped writes. Verify on the host too.
        python3 - "$work/$size.img" <<'PY'
import sys
with open(sys.argv[1], 'rb') as image:
    image.seek(-1024 * 1024, 2)
    assert bytes(i % 239 for i in range(510)) + b'SAVE' in image.read()
PY
    fi
done

# Fill every free cluster on a small card without allocating a large host file.
mkdir "$work/full"
python3 navy-apps/scripts/mkfat32.py --size 64M "$work/full" "$work/full.img"
python3 - "$work/full.img" "$work/full/filler" <<'PY'
import sys
with open(sys.argv[1], 'rb') as image, open(sys.argv[2], 'wb') as filler:
    boot = image.read(512)
    fsinfo = image.read(512)
    filler.truncate(int.from_bytes(fsinfo[488:492], 'little') * boot[13] * 512)
PY
python3 navy-apps/scripts/mkfat32.py --size 64M "$work/full" "$work/full.img"
touch "$work/root/expect-full"
python3 navy-apps/scripts/mkfat32.py "$work/root" "$work/build/ramdisk.img"
NEMU_SDCARD_MODE=rw check_boot full "$work/full.img"
if command -v fsck.fat >/dev/null; then
    fsck.fat -n "$work/full.img"
fi

# Exercise the same Kconfig settings as menuconfig. Spaces and a literal
# Make comment character in the path must survive creation and attachment.
configured="$work/menu card #1.img"
sed -i '/SDCARD_IMG_PATH\|SDCARD_WRITABLE\|SDCARD_FIXED_SIZE\|SDCARD_SIZE_MIB/d' "$NEMU_HOME/.config"
cat >> "$NEMU_HOME/.config" <<EOF
CONFIG_SDCARD_IMG_PATH="$configured"
CONFIG_SDCARD_WRITABLE=y
CONFIG_SDCARD_FIXED_SIZE=y
CONFIG_SDCARD_SIZE_MIB=64
EOF
make -s -C "$NEMU_HOME" syncconfig
make -s -C "$NEMU_HOME" sdcard-image SDCARD_SRC="$work/card"
[[ $(stat -c %s "$configured") == $((64 * 1024 * 1024)) ]]
make -s -C "$NEMU_HOME" -j"${JOBS:-4}" SC55_PREPARED=0 SCEMU_PREPARED=0 app
mv "$work/root/expect-full" "$work/"
python3 navy-apps/scripts/mkfat32.py "$work/root" "$work/build/ramdisk.img"
check_boot writable
sha256sum "$configured" > "$work/saved.sha256"
if make -s -C "$NEMU_HOME" sdcard-image >"$work/create-again.log" 2>&1; then
    echo 'Creating a second image at the same path should fail' >&2
    exit 1
fi
grep -qi 'refusing to replace' "$work/create-again.log"
NEMU_SDCARD_MODE=ro check_boot persisted
sha256sum --check "$work/saved.sha256"
