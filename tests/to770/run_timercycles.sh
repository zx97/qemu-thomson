#!/bin/sh
# MC6846 timer is clocked by the CPU E clock (cycles), not by QEMU's
# instruction-based virtual nanoseconds.  Program a 2000-cycle period on
# -M to770 with icount shift=10 and count a MUL/LEAX loop before the IRQ:
# with a cycle-based timer the loop runs ~80 times, while a virtual-time
# timer fires after ~480 instructions (~2000 us) regardless of instruction
# cycles.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
tmp=$(mktemp -d -p /dev/shm); trap 'rm -rf "$tmp"' EXIT

python3 - "$tmp/timer.rom" <<'PY'
import sys

ROM_SIZE = 0x1800
MON_BASE = 0x0800
code = bytearray()
labels = {}
fixups = []

def emit(*bs):
    code.extend(bs)

def label(name):
    labels[name] = len(code)

def branch(op, target):
    fixups.append((len(code) + 1, target))
    emit(op, 0)

label("entry")
emit(0x10, 0xCE, 0x9F, 0xFE)  # LDS #$9FFE
emit(0x7F, 0x60, 0x02)        # CLR $6002 (done flag)
emit(0x86, 0x07, 0xB7, 0xE7, 0xC6)  # LDA #$07; STA TMSB
emit(0x86, 0xCF, 0xB7, 0xE7, 0xC7)  # LDA #$CF; STA TLSB -> 1999
emit(0x86, 0x42, 0xB7, 0xE7, 0xC5)  # LDA #$42; STA TCR
emit(0x1C, 0xEF)                    # ANDCC #$EF
emit(0x8E, 0x00, 0x00)              # LDX #0
emit(0x86, 0x03, 0xC6, 0x01)        # LDA #3; LDB #1

label("loop")
emit(0x30, 0x01)              # LEAX 1,X
emit(0x3D)                    # MUL (11 cycles)
emit(0xB6, 0x60, 0x02)        # LDA $6002
branch(0x27, "loop")          # BEQ loop

emit(0x8C, 0x00, 0x64)        # CMPX #100
branch(0x24, "fail")          # BHS fail
emit(0x8C, 0x00, 0x28)        # CMPX #40
branch(0x25, "fail")          # BLO fail
emit(0x01)                    # success terminator

label("fail")
emit(0x14)                    # failure

label("irq")
emit(0x34, 0x06)              # PSHS A,B
emit(0xB6, 0xE7, 0xC0)        # LDA CSR
emit(0xB6, 0xE7, 0xC6)        # LDA TMSB (acknowledge)
emit(0x86, 0x01, 0xB7, 0x60, 0x02)  # LDA #1; STA $6002
emit(0x35, 0x06)              # PULS A,B
emit(0x3B)                    # RTI

for pos, target in fixups:
    code[pos] = (labels[target] - (pos + 1)) & 0xFF

rom = bytearray([0xFF] * ROM_SIZE)
rom[MON_BASE:MON_BASE + len(code)] = code
for vector, name in {
    0xFFF2: "irq", 0xFFF4: "irq", 0xFFF6: "irq", 0xFFF8: "irq",
    0xFFFA: "irq", 0xFFFC: "irq", 0xFFFE: "entry",
}.items():
    addr = 0xF000 + labels[name]
    off = MON_BASE + (vector - 0xF000)
    rom[off] = addr >> 8
    rom[off + 1] = addr & 0xFF
with open(sys.argv[1], "wb") as f:
    f.write(rom)
PY

if timeout 20 "$qemu" -M to770 -bios "$tmp/timer.rom" -display none -audio none \
        -accel tcg,one-insn-per-tb=on -icount shift=10; then
    echo "to770 timer cycles: PASS (period counted in CPU cycles)"
else
    echo "to770 timer cycles: FAIL (timer does not follow the CPU clock)" >&2
    exit 1
fi
