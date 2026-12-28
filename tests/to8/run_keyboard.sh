#!/bin/sh
# TO8D keyboard: the 6804 protocol must deliver Shift+1 (the AZERTY "1")
# and select "BASIC 512" in the boot menu, and BASIC must come up with its
# usual cyan background (palette entry 6).
#
# The BIOS decodes each serial bit by counting a three-instruction loop, so
# the run must use shift=12 (1 MHz instruction pacing) like the launcher.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
bios="$root/testdata/to8/to8d.rom"
basic="$root/testdata/to8/basic.rom"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$bios" ] || [ ! -e "$basic" ]; then
    echo "to8d keyboard: SKIP (BIOS or BASIC missing)"; exit 0
fi
tmp=$(mktemp -d -p /dev/shm); trap 'rm -rf "$tmp"' EXIT

# Hold Shift, then press and release 1 (digit keys are shifted on AZERTY).
cat > "$tmp/keys.txt" <<'EOF'
4000 down SHIFT
4100 down 1
4300 up 1
4400 up SHIFT
EOF

TO770_BASIC="$basic" TO770_KEY_SCRIPT="$tmp/keys.txt" TO770_DUMP_MS=9000 \
TO770_RENDER_DUMP="$tmp/f.bin" TO770_PALETTE_DUMP="$tmp/pal.bin" \
"$qemu" -M to8d -bios "$bios" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=12

python3 - "$tmp/f.bin" "$tmp/pal.bin" <<'PY'
import struct, sys
from collections import Counter

frame = open(sys.argv[1], 'rb').read()
pal = struct.unpack('<16H', open(sys.argv[2], 'rb').read())

# BASIC clears the screen: nearly every pixel is the background index (14),
# while the boot menu has thousands of text pixels.
idx, count = Counter(frame).most_common(1)[0]
if count < 60000:
    print(f"to8d keyboard: FAIL (menu still shown, {count} background pixels)",
          file=sys.stderr)
    sys.exit(1)

# The frame dump holds final palette indices (the TO770-mode XOR 8 is
# applied by the renderer); the background must be cyan.
c = pal[idx & 15]
r, g, b = c & 15, (c >> 4) & 15, (c >> 8) & 15
if not (g >= 12 and b >= 12 and r <= 3):
    print(f"to8d keyboard: FAIL (background palette {c:#06x} is not cyan)",
          file=sys.stderr)
    sys.exit(1)
print(f"to8d keyboard: PASS (BASIC screen, {count} background pixels, "
      f"palette {c:#06x} cyan)")
PY
