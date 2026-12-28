#!/usr/bin/env python3
"""Assemble a 6K TO7/70 monitor ROM that exercises the MC6846 timer.

The timer runs in continuous mode with a 100 us period and interrupt enabled.
Each IRQ handler checks that CSR bit 0 is set, reads TMSB to acknowledge it,
checks that CSR bit 0 is now clear, and counts the tick.  After three ticks the
ROM exits 0 (`$01`); any failure exits 1 (`$02`).

Layout: 2K at $E800 (unused, $FF) then 4K at $F000 with the code and vectors.
"""

import sys
from pathlib import Path

ROM_SIZE = 0x1800
MON_BASE = 0x0800


def main(argv):
    if len(argv) != 2:
        print(f"usage: {argv[0]} OUT.rom", file=sys.stderr)
        return 2
    out = Path(argv[1])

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
    emit(0x10, 0xCE, 0x9F, 0xFE)   # LDS #$9FFE (base RAM)
    emit(0x86, 0x00)               # LDA #0
    emit(0xB7, 0x60, 0x00)         # STA $6000  (tick count)
    emit(0xB7, 0x60, 0x01)         # STA $6001  (error)

    # 100 us period: preset 99, prescaler 1, continuous, IRQ enabled.
    emit(0x86, 0x00)               # LDA #$00
    emit(0xB7, 0xE7, 0xC6)         # STA TMSB
    emit(0x86, 99)                 # LDA #99
    emit(0xB7, 0xE7, 0xC7)         # STA TLSB  -> latch = 99
    emit(0x86, 0x42)               # LDA #$42  (IRQ enable | sys clock | run)
    emit(0xB7, 0xE7, 0xC5)         # STA TCR
    emit(0x1C, 0xEF)               # ANDCC #$EF  (clear I)

    label("loop")
    emit(0xB6, 0x60, 0x01)         # LDA $6001
    branch(0x26, "fail")           # BNE fail
    emit(0xB6, 0x60, 0x00)         # LDA $6000
    emit(0x81, 0x03)               # CMPA #3
    branch(0x26, "loop")           # BNE loop
    emit(0x01)                     # success

    label("fail")
    emit(0x14)                     # failure (undefined opcode)

    label("irq")
    emit(0x34, 0x06)               # PSHS A,B
    emit(0xB6, 0xE7, 0xC0)         # LDA CSR
    emit(0x84, 0x01)               # ANDA #1
    branch(0x27, "bad")            # BEQ bad   (timer flag must be set)
    emit(0xB6, 0xE7, 0xC6)         # LDA TMSB  (acknowledge)
    emit(0xB6, 0xE7, 0xC0)         # LDA CSR
    emit(0x84, 0x01)               # ANDA #1
    branch(0x26, "bad")            # BNE bad   (flag must be cleared)
    emit(0x7C, 0x60, 0x00)         # INC $6000
    emit(0x35, 0x06)               # PULS A,B
    emit(0x3B)                     # RTI

    label("bad")
    emit(0x86, 0x01)               # LDA #1
    emit(0xB7, 0x60, 0x01)         # STA $6001
    emit(0x35, 0x06)               # PULS A,B
    emit(0x3B)                     # RTI

    label("rti")
    emit(0x3B)

    for pos, target in fixups:
        code[pos] = (labels[target] - (pos + 1)) & 0xFF

    rom = bytearray([0xFF] * ROM_SIZE)
    rom[MON_BASE:MON_BASE + len(code)] = code

    vectors = {
        0xFFF2: "rti", 0xFFF4: "rti", 0xFFF6: "rti", 0xFFF8: "irq",
        0xFFFA: "rti", 0xFFFC: "rti", 0xFFFE: "entry",
    }
    for vector, name in vectors.items():
        addr = 0xF000 + labels[name]
        off = MON_BASE + (vector - 0xF000)
        rom[off] = (addr >> 8) & 0xFF
        rom[off + 1] = addr & 0xFF

    out.write_bytes(bytes(rom))
    print(f"wrote {out}: {len(code)} bytes of code")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
