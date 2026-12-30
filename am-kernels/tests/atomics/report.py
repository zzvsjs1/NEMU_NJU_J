"""Check guest assertions, execution engines and the host atomic backend."""

import re
import sys
from pathlib import Path


isa, engine = sys.argv[1:]
rv32e = isa in ("riscv32e", "riscv32e-nanos")
guest = Path(f"{isa}-guest.txt").read_text()
config = Path(f"{isa}.config").read_text()
log = Path(f"{isa}-{engine}.log").read_text(errors="replace")
log = re.sub(r"\x1b\[[0-9;]*m", "", log)


def require(condition, message):
    if not condition:
        raise SystemExit(f"{isa} {engine} failed: {message}")


def expect(pattern, text):
    require(re.search(pattern, text), f"missing {pattern!r}")


require(re.findall(r"HIT (GOOD|BAD) TRAP", log) == ["GOOD"], "expected exactly one good trap")
require("ABORT" not in log and "AM Panic" not in log, "unexpected failure")
expect(r"CONFIG_ENGINE_INTERPRETER=y", config)
if rv32e:
    require("_JIT=y" not in config, "unexpected JIT configuration")
elif engine == "jit":
    expect(r"JIT instructions = [1-9][0-9]*", log)
else:
    expect(r"jit: disabled by NEMU_DISABLE_JIT=1", log)

# Restrict these checks to the atomic object. Unrelated library routines
# can contain their own locked operations, and xchg %ax,%ax is a NOP.
host = Path(f"{isa}-host.txt").read_text()
for pattern in (r"\block cmpxchg\s", r"\block xadd\s", r"\bxchg\s+[^\n]*\("):
    expect(pattern, host)

expect(r"<atomic_xchg>:", guest)
exchange = guest.split("<atomic_xchg>:", 1)[1].split("\n\n", 1)[0]
stats = re.findall(r"atomics: native=(\d+) serial=(\d+) sc_success=(\d+) sc_failure=(\d+)", log)
require(len(stats) == 1, "missing or duplicated atomic statistics")
native, serial, success, failure = map(int, stats[0])
markers = ["EXCHANGE"]
if rv32e:
    expect(r"CONFIG_RVE=y", config)
    require(("CONFIG_RV32E_A=y" in config) == (isa == "riscv32e-nanos"), "wrong RV32E atomic configuration")

if isa == "riscv32e":
    expect(r"csrrci\s+\w+,mstatus,8", exchange)
    expect(r"csrs\s+mstatus,", exchange)
    require(native == serial == success == failure == 0, "unexpected hardware operation")
else:
    require(native > 0 and serial == 0, "expected native atomics for all aligned operands")
    require(success > 0 and failure > 0, "both successful and failed SC must execute")
    expect(r"\bamoswap\.w\.aqrl\b", exchange)
    base = {"riscv32": "rv32i", "riscv64": "rv64i", "riscv32e-nanos": "rv32e"}[isa]
    expect(rf'Tag_RISCV_arch: "{base}[^"]*_a\d', Path(f"{isa}-attributes.txt").read_text())

    for width in ("wd" if isa == "riscv64" else "w"):
        for op in ("lr", "sc", "amoswap", "amoadd", "amoxor", "amoand", "amoor", "amomin", "amomax", "amominu", "amomaxu"):
            expect(rf"\b{op}\.{width}\b", guest)

        for op, order in (("lr", "aqrl"), ("sc", "aqrl"), ("amoswap", "aqrl"), ("amoxor", "aq"), ("amoand", "rl")):
            expect(rf"\b{op}\.{width}\.{order}\b", guest)

    markers.append("COMPILER")
    if isa == "riscv64":
        markers.append("DOUBLEWORD")

    markers.append("AMO")
    if rv32e:
        expect(r"\bamoadd\.w\s+a5,a5,\(a5\)", guest)
        markers.append("RV32E")

    markers.extend(["ABA", "SWITCH", "DMA", "FAULTS", "CODE", "PREEMPT"])

expected = [f"ATOMIC {name} OK" for name in markers] + ["ATOMIC COMPLETE"]
actual = re.findall(r"^ATOMIC .+$", log, re.M)
require(actual == expected, f"unexpected guest markers {actual}")
print(f"{isa} {engine} PASS native={native} serial={serial} sc_success={success} sc_failure={failure} halt=GOOD")
