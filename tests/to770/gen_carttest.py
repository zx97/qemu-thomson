#!/usr/bin/env python3
"""Assemble a 2-bank MEMO7 cartridge that checks the bank decoder.

Bank 0 holds the code (duplicated at the same address in bank 1, because the
CPU keeps fetching across a bank switch).  Data at offset 0/1/5 differs between
banks; a write to $0005 selects bank 1 and a read of $0000 selects bank 0.
The ROM exits 0 (`$01`) when every access sees the expected bank.
"""

import sys
from pathlib import Path

BANK = 0x4000
CODE_AT = 0x0100


def main(argv):
    if len(argv) != 2:
        print(f"usage: {argv[0]} OUT.bin", file=sys.stderr)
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

    # Write to $0005: offset & 3 = 1 selects bank 1.
    emit(0xB7, 0x00, 0x05)         # STA $0005
    emit(0xB6, 0x00, 0x05)         # LDA $0005   (bank 1, offset >= 4)
    emit(0x81, 0x33)               # CMPA #$33
    branch(0x26, "fail")
    emit(0xB6, 0x00, 0x01)         # LDA $0001   (bank 1, offset 1 -> bank 1)
    emit(0x81, 0x44)               # CMPA #$44
    branch(0x26, "fail")
    emit(0xB6, 0x00, 0x00)         # LDA $0000   (bank 1 data, then bank 0)
    emit(0x81, 0x22)               # CMPA #$22
    branch(0x26, "fail")
    emit(0xB6, 0x00, 0x00)         # LDA $0000   (bank 0 now)
    emit(0x81, 0x11)               # CMPA #$11
    branch(0x26, "fail")
    emit(0x01)                     # success
    label("fail")
    emit(0x14)                     # undefined page-0 opcode: exit 1

    for pos, target in fixups:
        code[pos] = (labels[target] - (pos + 1)) & 0xFF

    rom = bytearray([0xFF] * (2 * BANK))
    # Bank data (offsets 0, 1, 5) differs between the two banks.
    rom[0 * BANK + 0] = 0x11
    rom[0 * BANK + 1] = 0x99
    rom[0 * BANK + 5] = 0x55
    rom[1 * BANK + 0] = 0x22
    rom[1 * BANK + 1] = 0x44
    rom[1 * BANK + 5] = 0x33

    # The code is fetched from whichever bank is selected, so it must live at
    # the same address in both.
    for bank in (0, 1):
        base = bank * BANK
        rom[base + CODE_AT:base + CODE_AT + len(code)] = code

    out.write_bytes(bytes(rom))
    print(f"wrote {out}: 2 banks, {len(code)} bytes of code at $%04x" % CODE_AT)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
