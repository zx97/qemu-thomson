#!/usr/bin/env python3
"""Check the QEMU rendered frames against an independent decode of the VRAM.

QEMU writes two 16K dumps per frame:

  frame_NNNN.bin   raw video RAM (colour bank, then shape bank)
  render_NNNN.bin  palette indices produced by the video device: the
                   320x200 logical raster, each dot doubled horizontally
                   (640x200) since the device renders the real 640-dot line

This tool decodes the raw dump with the documented TO7/70 rules (shape byte
bit 7 = leftmost pixel, colour byte bits 2-0 background, 5-3 foreground,
bit 6 form pastel, bit 7 background pastel) and compares byte for byte.
"""

import sys
from pathlib import Path

W, H = 320, 200


def decode(vram):
    colour = vram[0x0000:0x2000]
    shape = vram[0x2000:0x4000]
    out = bytearray(W * H)
    for row in range(H):
        for col in range(40):
            pos = row * 40 + col
            s = shape[pos]
            c = colour[pos]
            bg = (c & 7) | (8 if c & 0x80 else 0)
            fg = ((c >> 3) & 7) | (8 if c & 0x40 else 0)
            base = (row * W) + col * 8
            for bit in range(8):
                out[base + bit] = fg if s & (0x80 >> bit) else bg
    return bytes(out)


def compare(vram_path, render_path):
    vram = Path(vram_path).read_bytes()
    if len(vram) != 0x4000:
        print(f"{vram_path}: {len(vram)} bytes", file=sys.stderr)
        return 1
    expected = decode(vram)
    got = Path(render_path).read_bytes()
    # The video device renders the 640-dot line, i.e. every 320-mode dot is
    # written twice.  Accept the logical 320x200 frame too, so the checker
    # works with both dumps.
    if len(got) == len(expected) * 2:
        expected = bytes(b for px in expected for b in (px, px))
    if got != expected:
        diff = sum(1 for a, b in zip(got, expected) if a != b)
        print(f"{render_path}: {diff} differing pixels", file=sys.stderr)
        return 1
    return 0


def main(argv):
    if len(argv) == 3:
        if compare(argv[1], argv[2]):
            return 1
        print("render: frame matches the VRAM decode")
        return 0
    if len(argv) != 2:
        print(f"usage: {argv[0]} FRAME_DIR | VRAM.bin RENDER.bin",
              file=sys.stderr)
        return 2
    d = Path(argv[1])
    frames = sorted(d.glob("frame_*.bin"))
    renders = sorted(d.glob("render_*.bin"))
    if not frames:
        print("no frame_*.bin found", file=sys.stderr)
        return 1
    if len(frames) != len(renders):
        print(f"{len(frames)} VRAM dumps but {len(renders)} rendered frames",
              file=sys.stderr)
        return 1
    bad = 0
    for frame, render in zip(frames, renders):
        if compare(frame, render):
            bad += 1
    if bad:
        return 1
    print(f"render: {len(frames)} frames match the VRAM decode")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
