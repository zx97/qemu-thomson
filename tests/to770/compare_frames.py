#!/usr/bin/env python3
"""Compare per-frame QEMU VRAM dumps with the Pulsar II reference frames."""

import sys
from pathlib import Path


def main(argv):
    if len(argv) != 3:
        print(f"usage: {argv[0]} QEMU_DIR EXPECTED_DIR", file=sys.stderr)
        return 2
    qdir = Path(argv[1])
    edir = Path(argv[2])
    qfiles = sorted(qdir.glob("frame_*.bin"))
    ecount = len(list(edir.glob("shape_*.bin")))
    if len(qfiles) != ecount:
        print(f"MISMATCH frame count: qemu={len(qfiles)} reference={ecount}",
              file=sys.stderr)
        return 1

    bad = 0
    for i, qf in enumerate(qfiles):
        q = qf.read_bytes()
        shape = (edir / f"shape_{i:04d}.bin").read_bytes()
        colour = (edir / f"colour_{i:04d}.bin").read_bytes()
        if q[0x2000:0x4000] != shape or q[0:0x2000] != colour:
            ds = sum(1 for a, b in zip(q[0x2000:0x4000], shape) if a != b)
            dc = sum(1 for a, b in zip(q[0:0x2000], colour) if a != b)
            if bad < 5:
                print(f"frame {i}: shape {ds} diffs, colour {dc} diffs",
                      file=sys.stderr)
            bad += 1

    if bad:
        print(f"{bad}/{len(qfiles)} frames differ", file=sys.stderr)
        return 1

    print(f"Pulsar II terrain: {len(qfiles)} frames identical "
          f"(shape + colour)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
