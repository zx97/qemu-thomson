#!/usr/bin/env python3
"""Build a Thomson .k7 cassette image from a binary.

A .k7 file is the demodulated tape signal, eight bits per byte, most
significant bit first (DCMO5 Readbitk7).  Every byte of the *tape* is sent
as an 11-bit frame: one 0 start bit, the eight data bits low bit first, two
1 stop bits.  Packing those frames back to 8-bit groups is what makes the
file look like the data: for a byte d the first eight signal bits are
`0 d0..d6`, i.e. the byte value itself.

Blocks, as parsed by to770_k7_parse and the ROMs:
    0x3c  type  length  payload...  checksum
with type 0x00 = namefile (name 8 chars + extension 3 chars), 0x01 = data,
0xff = end of tape.  A leader of 1 bits (0xff bytes) precedes each block.

Usage:
    make_k7.py program.bin tape.k7 [NAME] [EXT] [LEADER]
program.bin is the 5-byte Thomson container (00, len16, addr16) followed by
the payload, i.e. the file saved by the monitor to cassette.
"""
import sys


def frame(bits, byte):
    """Append the 11 signal bits of one tape byte to the bit list."""
    bits.append(0)
    for i in range(8):
        bits.append((byte >> i) & 1)
    bits.append(1)
    bits.append(1)


def pack(bits):
    out = bytearray()
    for i in range(0, len(bits) - 7, 8):
        v = 0
        for b in bits[i:i + 8]:
            v = (v << 1) | b
        out.append(v)
    return out


def block(kind, payload, lead=0x100):
    body = bytes([0x3c, kind, len(payload) & 0xFF]) + payload
    cks = sum(body[1:]) & 0xFF
    body += bytes([cks])
    bits = []
    # leader: pure 1 level, as whole 0xff tape bytes
    for _ in range(lead):
        frame(bits, 0xFF)
    for b in body:
        frame(bits, b)
    return bits


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    src, dst = sys.argv[1], sys.argv[2]
    name = (sys.argv[3] if len(sys.argv) > 3 else "PROG").ljust(8)[:8]
    ext = (sys.argv[4] if len(sys.argv) > 4 else "BIN").ljust(3)[:3]
    leader = int(sys.argv[5], 0) if len(sys.argv) > 5 else 0x100

    data = open(src, "rb").read()
    # Namefile block: 8 chars of name, 3 of extension, then 9 bytes of
    # file metadata (type, load address, length...).  Real images carry
    # them; a block without them is rejected by the ROM's loader.
    meta = bytes([0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00])
    bits = block(0x00, name.encode("ascii") + ext.encode("ascii") + meta,
                 leader)
    for off in range(0, len(data), 0xF0):
        bits += block(0x01, data[off:off + 0xF0], leader)
    bits += block(0xFF, b"", leader)
    img = pack(bits)
    open(dst, "wb").write(img)
    print("%s: %d bytes (%d tape bytes, %d baud seconds at 1200)"
          % (dst, len(img), len(bits) // 11, len(bits) // 1200))
    return 0


if __name__ == "__main__":
    sys.exit(main())
