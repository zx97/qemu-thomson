#!/bin/sh
# Sonic 2 (local TO8D image): the protected boot loader loads sectors through
# the cartridge RAM window, decompresses its code and reaches the title
# screen.  This is the regression test for the swapped 8 KB cartridge window
# and the $E7E6 write-enable bit: without it the loader reads zeros, runs
# into the BIOS event loop and leaves a white screen.
# It also checks the title raster gradient on every frame and, after pressing
# FIRE, that the EHZ level frames do not flicker (frames published on time).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
bios="$root/testdata/to8/to8d.rom"
basic="$root/testdata/to8/basic.rom"
disk="$root/testdata/sonic-2_to8fd/sonic-2_to8.fd"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$bios" ] || [ ! -e "$basic" ] || [ ! -e "$disk" ]; then
    echo "to8d sonic 2: SKIP (ROMs or Sonic disk missing)"; exit 0
fi
tmp=$(mktemp -d -p /dev/shm); trap 'rm -rf "$tmp"' EXIT

# The boot-menu shortcut B selects "1 BASIC 512" with the disk inserted,
# which boots the disk loader.  Guest time is deterministic, so the faster
# shift=10 run produces the same title screen as the 1 MHz launcher.
cat > "$tmp/keys.txt" <<'EOF'
4000 down B
4200 up B
36000 down FIRE
36300 up FIRE
EOF

TO770_BASIC="$basic" TO770_KEY_SCRIPT="$tmp/keys.txt" TO770_DUMP_MS=34500 \
TO770_RENDER_DUMP="$tmp/f.bin" TO770_PALETTE_DUMP="$tmp/pal.bin" \
TO770_RENDER_DIR="$tmp/frames" TO770_RENDER_FROM=800 TO770_RENDER_EVERY=1 \
TO770_RENDER_RGB=1 \
"$qemu" -M to8d -bios "$bios" \
    -drive if=none,id=fd0,format=raw,file="$disk" \
    -display none -audio none -accel tcg,one-insn-per-tb=on -icount shift=10

python3 - "$tmp/f.bin" "$tmp/pal.bin" "$tmp/frames" <<'PY'
import struct, sys
from collections import Counter
from pathlib import Path

frame = open(sys.argv[1], "rb").read()
pal = struct.unpack("<16H", open(sys.argv[2], "rb").read())
colors = Counter(pal[b & 15] for b in frame)
colored = sum(n for c, n in colors.items() if c not in (0x000, 0xFFF))
if len(colors) < 8 or colored < 25000:
    print(f"to8d sonic 2: FAIL (no title screen: {len(colors)} colours, "
          f"{colored} coloured pixels)", file=sys.stderr)
    sys.exit(1)

# Every displayed frame must keep the blue-to-white sky raster gradient.
# When a mid-frame $E7DD write logged the page change (next line) before the
# border (current line), the replay stopped at that inversion and dropped
# all later palette writes: the gradient vanished for that frame.  The sky
# column left of the logo has several colours while the raster runs.
frames = sorted(Path(sys.argv[3]).glob("frame_*.rgb"))
seen_gradient = 0
bad = []
for f in frames:
    data = f.read_bytes()
    col = set()
    for y in range(140, 182):
        o = (y * 640 + 20) * 3
        col.add(data[o:o + 3])
    if len(col) >= 4:
        seen_gradient += 1
    elif seen_gradient:
        bad.append(f.name)
if seen_gradient < 30 or bad:
    print(f"to8d sonic 2: FAIL (raster gradient missing on {len(bad)} frames: "
          f"{bad[:5]}, {seen_gradient} good frames)", file=sys.stderr)
    sys.exit(1)
print(f"to8d sonic 2: title OK ({len(colors)} colours, "
      f"{colored} coloured pixels, gradient on {seen_gradient} frames)")
PY

# Press FIRE on the title (the game fades out and loads the EHZ level, which
# takes about 40 s of guest time on this machine), then capture consecutive
# gameplay frames.  The level swaps pages mid-frame every few frames; the
# frame must be published at the end of the visible area from the guest
# cycle counter, otherwise the renderer reads the page after the game has
# started redrawing it and every swap shows a single corrupted frame.
TO770_BASIC="$basic" TO770_KEY_SCRIPT="$tmp/keys.txt" TO770_DUMP_MS=86000 \
TO770_RENDER_DIR="$tmp/play" TO770_RENDER_FROM=4150 TO770_RENDER_EVERY=1 \
TO770_RENDER_RGB=1 \
"$qemu" -M to8d -bios "$bios" \
    -drive if=none,id=fd0,format=raw,file="$disk" \
    -display none -audio none -accel tcg,one-insn-per-tb=on -icount shift=10

python3 - "$tmp/play" <<'PY'
import sys
from pathlib import Path

frames = sorted(Path(sys.argv[1]).glob("frame_*.rgb"))
if len(frames) < 100:
    print(f"to8d sonic 2: FAIL (only {len(frames)} gameplay frames)",
          file=sys.stderr)
    sys.exit(1)
data = [f.read_bytes() for f in frames]
last = data[-1]
colours = len({last[i:i + 3] for i in range(0, len(last), 3)})
if colours < 8:
    print(f"to8d sonic 2: FAIL (gameplay not reached: {colours} colours)",
          file=sys.stderr)
    sys.exit(1)


def changed(a, b):
    n = 0
    for i in range(0, len(a), 12):       # every fourth pixel
        if (abs(a[i] - b[i]) > 10 or abs(a[i + 1] - b[i + 1]) > 10 or
                abs(a[i + 2] - b[i + 2]) > 10):
            n += 1
    return n


glitches = []
for i in range(1, len(data) - 1):
    cp = changed(data[i], data[i - 1])
    cn = changed(data[i], data[i + 1])
    cs = changed(data[i - 1], data[i + 1])
    if cp > 250 and cn > 250 and cs < 75:
        glitches.append(frames[i].name)
if glitches:
    print(f"to8d sonic 2: FAIL (flicker: {len(glitches)} corrupted frames, "
          f"first {glitches[:3]})", file=sys.stderr)
    sys.exit(1)
print(f"to8d sonic 2: PASS (title gradient + {len(frames)} stable gameplay "
      f"frames)")
PY
