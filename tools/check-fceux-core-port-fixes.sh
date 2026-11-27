#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/../fceux-am/src"

exec python3 - <<'PY'
import re
from pathlib import Path

# Match C++ tokens so spacing and line wrapping can change without turning a
# different identifier or operator into a match. Keep quoted literals intact.
token_pattern = re.compile(rb"""
    //[^\n]* | /\*.*?\*/ | "(?:\\.|[^"\\\n])*" | '(?:\\.|[^'\\\n])*'
    | \w+ | >>= | <<= | <=> | ->\* | \.\.\. | \#\# | :: | -> | \.\*
    | \+\+ | -- | && | \|\| | << | >> | [!<>=+*/%&|^\-]= | [^\s]
""", re.DOTALL | re.VERBOSE)


def tokens(data):
    # Join backslash-continued lines before recognising comments and tokens.
    data = re.sub(rb"\\\r?\n", b"", data)
    return [token for token in token_pattern.findall(data)
            if not token.startswith((b"//", b"/*"))]


def check(filename, cases):
    source = tokens(Path(filename).read_bytes())
    for snippet, reason in cases:
        expected = tokens(snippet.encode("ascii"))
        if not any(source[i:i + len(expected)] == expected
                   for i, token in enumerate(source) if token == expected[0]):
            raise SystemExit(f"FAIL: {filename}: {reason}")


check("x6502.cpp", [
    ("writeb(A, V);", "CPU write helper missing"),
    ("_DB = V;", "CPU writes must refresh the open-bus data latch"),
])

check("ops.inc", [
    ("GetABIWR(A,_X); A = ((_Y&((A>>8)+1)) << 8) | (A & 0xff); WrMem(A,A>>8);", "SYA illegal opcode fix missing"),
    ("GetABIWR(A,_Y); A = ((_X&((A>>8)+1)) << 8) | (A & 0xff); WrMem(A,A>>8);", "SXA illegal opcode fix missing"),
])

check("ppu.cpp", [
    ("int start=0;", "Old PPU sprite copy must honour the left-edge sprite mask"),
    ("if(PPU[1] & 0x04)", "Old PPU sprite copy must test the sprite left-edge mask bit"),
    ("for(int i=start;i<256;i++)", "Old PPU sprite copy must skip masked left-edge pixels"),
    ("#define READPALNOGS(ofs)", "New PPU needs raw palette reads before per-pixel grayscale"),
    ("uint8 ppu1[8];", "New PPU must sample PPU mask bits for each fetched pixel"),
    ("if(bgdata.main[xt+2].ppu1[xp]&1)", "New PPU must apply grayscale per pixel"),
    ("FCEU_MemoryRand(NTARAM, 0x800, true);", "PPU nametable power-on memory initialisation missing"),
    ("PALRAM[0x1C] = PALRAM[0x18] = PALRAM[0x14] = PALRAM[0x10];", "PPU palette mirror initialisation missing"),
])

check("cart.cpp", [
    ("if (CHRmask1[chip] >= (unsigned int)(-1)) CHRmask1[chip] = 0;", "CHR 1 KiB mask underflow guard missing"),
])

check("ines.cpp", [
    ("kChrWindowBytes = 8 * 1024;", "CHR backing window must cover 8 KiB"),
    ("backing_bytes = CHRRAMSize < kChrWindowBytes ? kChrWindowBytes : CHRRAMSize;", "CHR-RAM allocation must cover a complete window"),
    ("memset(VROM + CHRRAMSize, 0, backing_bytes - CHRRAMSize);", "CHR-RAM window padding must be zero"),
    ("if (multiplier > (max_rom_bytes >> exponent)) return false;", "NES 2.0 size must be bounded before shifting"),
    ("uint64(fp->size) < required_bytes", "iNES loader must check that the file contains its declared sections"),
    ("ROM = ReadRomSection(fp, prg_file_bytes, prg_map_bytes);", "iNES loader must read the declared PRG size"),
    ("VROM = ReadRomSection(fp, chr_file_bytes, backing_bytes);", "iNES loader must read the declared CHR size"),
    ("FCEU_fread(data, 1, file_bytes, fp) != file_bytes", "iNES loader must detect incomplete section reads"),
    ("SetupCartCHRMapping(0, VROM, chr_map_bytes, 0);", "iNES loader must map byte-accurate CHR data"),
])

check("boards/mmc5.cpp", [
    ("setprg32(0x8000, ((PRGBanks[3] & 0x7F) >> 2));", "MMC5 32 KiB PRG mode must use register 5117"),
    ("for (x = 0; x < 8; x++) CHRBanksA[x] = 0;", "MMC5 CHR bank reset values must be zero"),
    ("NTAMirroring = NTFill = ATFill = 0;", "MMC5 nametable fill reset values must be zero"),
])

check("boards/mmc3.cpp", [
    ("ws = (info->wram_size + info->battery_wram_size) / 1024;", "MMC3 must honour NES 2.0 WRAM size"),
])

check("boards/bandai.cpp", [
    ("if ((x24c0x_addr & 0x78) != 0x50)", "Bandai X24C02 must reject wrong I2C device addresses"),
    ("SetWriteHandler(0x6000, 0xFFFF, BandaiWrite);", "Bandai mapper 16 submapper writes must include 0x6000-0x7fff"),
])

check("boards/datalatch.cpp", [
    ("info->ines2 && info->submapper == 2", "Mapper 2/3 bus conflicts must be gated by NES 2.0 submapper 2"),
])

check("boards/71.cpp", [
    ("static int hardmirr;", "Mapper 71 must preserve hardwired mirroring"),
])

check("boards/n106.cpp", [
    ("LengthCache[w] = 256 - (V & 0xFC);", "N106 audio length cache fix missing"),
    ("SyncMirror();", "Mapper 19 restore must sync mirroring before FixNTAR"),
])

check("boards/vrc2and4.cpp", [
    ("IRQMode = V & 4;", "VRC2/4 cycle IRQ mode missing"),
])

check("boards/vrc7.cpp", [
    ("IRQMode = V & 4;", "VRC7 cycle IRQ mode missing"),
])

print("fceux-am core port checks passed")
PY
