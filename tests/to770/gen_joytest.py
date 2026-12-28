#!/usr/bin/env python3
"""Assemble a ROM that reads the game port and checks it.

The ROM configures the game PIA ($E7CC-$E7CF) for input and compares the two
data registers with a table at $0100 (patched by the runner).  Exit 0 (`$01`)
on a match, 1 (`$02`) otherwise.  The runner sets `TO770_JOY` for each case.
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
    code += bytes([0x10, 0xce, 0x9f, 0xfe])        # LDS #$9FFE
    # CRA/CRB bit 2 clear selects the DDR, set selects the data register.
    code += bytes([0x86, 0x00, 0xb7, 0xe7, 0xce])  # LDA #0; STA CRA
    code += bytes([0x86, 0x00, 0xb7, 0xe7, 0xcc])  # LDA #0; STA DDRA (input)
    code += bytes([0x86, 0x04, 0xb7, 0xe7, 0xce])  # LDA #4; STA CRA (data)
    code += bytes([0x86, 0x00, 0xb7, 0xe7, 0xcf])  # LDA #0; STA CRB
    code += bytes([0x86, 0x00, 0xb7, 0xe7, 0xcd])  # LDA #0; STA DDRB (input)
    code += bytes([0x86, 0x04, 0xb7, 0xe7, 0xcf])  # LDA #4; STA CRB (data)

    code += bytes([0xb6, 0xe7, 0xcc])              # LDA $E7CC (directions)
    code += bytes([0xb1, TABLE >> 8, TABLE & 0xff])  # CMPA table
    code += bytes([0x26, 0x09])                    # BNE fail
    code += bytes([0xb6, 0xe7, 0xcd])              # LDA $E7CD (buttons)
    code += bytes([0xb1, (TABLE + 1) >> 8, (TABLE + 1) & 0xff])
    code += bytes([0x26, 0x01])                    # BNE fail
    code += bytes([0x01])                          # success
    code += bytes([0x14])                          # fail (undefined opcode)

    image = bytearray(TABLE + 2)
    image[:len(code)] = code
    out.write_bytes(bytes(image))
    print(f"wrote {out}: {len(code)} bytes of code")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
