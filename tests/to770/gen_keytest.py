#!/usr/bin/env python3
"""Build a ROM that scans the TO7/70 keyboard matrix and checks it.

The ROM drives each of the eight columns low on port B (system PIA, `$E7C9`
with DDRB = $FF), reads the rows on port A (`$E7C8` with DDRA = 0) and
compares the eight readings with a table at `$0100`.  Exit 0 (`$01`) on a
match, exit 1 (`$14`, an undefined page-0 opcode) otherwise.

The runner patches the table with the expected row byte for each column and
sets `TO770_KEYS` to the key under test.
"""

import sys
from pathlib import Path

TABLE = 0x0100


def main(argv):
    if len(argv) != 2:
        print(f"usage: {argv[0]} OUT.bin", file=sys.stderr)
        return 2
    out = Path(argv[1])

    code = bytearray()
    # 6821: bit 2 of CRA/CRB clear selects the DDR, set selects the data reg.
    code += bytes([0x86, 0x00, 0xb7, 0xe7, 0xca])   # LDA #0; STA CRA (DDR)
    code += bytes([0x86, 0x00, 0xb7, 0xe7, 0xc8])   # LDA #0; STA DDRA (input)
    code += bytes([0x86, 0x04, 0xb7, 0xe7, 0xca])   # LDA #4; STA CRA (data)
    code += bytes([0x86, 0x00, 0xb7, 0xe7, 0xcb])   # LDA #0; STA CRB (DDR)
    code += bytes([0x86, 0x07, 0xb7, 0xe7, 0xc9])   # LDA #7; STA DDRB
    code += bytes([0x86, 0x04, 0xb7, 0xe7, 0xcb])   # LDA #4; STA CRB (data)
    code += bytes([0x8e, TABLE >> 8, TABLE & 0xff])  # LDX #TABLE

    for col in range(8):
        # Column strobe: the low three port B bits select the column.
        code += bytes([0x86, col])                    # LDA #column
        code += bytes([0xb7, 0xe7, 0xc9])             # STA ORB
        code += bytes([0xb6, 0xe7, 0xc8])             # LDA PRA (rows)
        code += bytes([0xa1, 0x80])                   # CMPA ,X+
        code += bytes([0x27, 0x01])                   # BEQ next
        code += bytes([0x14])                         # fail: undefined opcode
    code += bytes([0x01])                             # exit 0 (capture)

    image = bytearray(TABLE + 8)
    image[:len(code)] = code
    out.write_bytes(bytes(image))
    print(f"wrote {out} ({len(code)} bytes of code)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
