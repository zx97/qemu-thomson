#!/usr/bin/env python3
"""Decode a 16K TO7/70 VRAM dump (8K colour + 8K shape) to a PNG."""

import struct
import sys
import zlib
from pathlib import Path

# 8-colour Thomson palette, 4-bit RGB levels, gamma 2.8 (same as Pulsar II).
PALETTE4 = [
    (0x0, 0x0, 0x0), (0xF, 0x0, 0x0), (0x0, 0xF, 0x0), (0xF, 0xF, 0x0),
    (0x0, 0x0, 0xF), (0xF, 0x0, 0xF), (0x0, 0xF, 0xF), (0xF, 0xF, 0xF),
]


def channel(v):
    return round(255.0 * (v / 15.0) ** (1.0 / 2.8))


PALETTE = [bytes([channel(r), channel(g), channel(b)]) for r, g, b in PALETTE4]


def write_png(path, width, height, pixels):
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw.extend(pixels[y * width * 3:(y + 1) * width * 3])

    def chunk(kind, data):
        c = struct.pack(">I", len(data)) + kind + data
        return c + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    Path(path).write_bytes(png)


def main(argv):
    if len(argv) not in (3, 4):
        print(f"usage: {argv[0]} VRAM.bin OUT.png [--shape|--colour]", file=sys.stderr)
        return 2
    vram = Path(argv[1]).read_bytes()
    if len(vram) != 0x4000:
        print(f"expected 16384 bytes, got {len(vram)}", file=sys.stderr)
        return 1
    out = argv[2]
    mode = argv[3] if len(argv) == 4 else None

    # Shape plane at 0x2000, colour plane at 0x0000.
    shape = vram[0x2000:0x4000]
    colour = vram[0x0000:0x2000]

    pixels = bytearray(320 * 200 * 3)
    for row in range(200):
        base = (row // 8) * 320 + (row % 8) * 40
        for col in range(40):
            s = shape[base + col]
            c = colour[base + col]
            for bit in range(8):
                if mode == "--shape":
                    idx = 7 if s & (0x80 >> bit) else 0
                elif mode == "--colour":
                    idx = 7 if c & (0x80 >> bit) else 0
                else:
                    idx = ((c >> 3) & 7) if s & (0x80 >> bit) else (c & 7)
                p = ((row * 320) + col * 8 + bit) * 3
                pixels[p:p + 3] = PALETTE[idx]

    write_png(out, 320, 200, pixels)
    print(f"wrote {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
