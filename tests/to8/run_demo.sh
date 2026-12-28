#!/bin/sh
# HCL Mega Demo (M2 acceptance): the disk must boot from the TO8D menu,
# load its intro and show the raster palette change ("copper bars"):
# the scroll text band uses a different palette entry than the logo band.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
bios="$root/testdata/to8/to8d.rom"
basic="$root/testdata/to8/basic.rom"
disk="$root/testdata/hcl-mega-demo/hcl-mega-demo_to8.fd"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$bios" ] || [ ! -e "$basic" ] || [ ! -e "$disk" ]; then
    echo "to8d demo: SKIP (ROMs or HCL image missing)"; exit 0
fi
tmp=$(mktemp -d -p /dev/shm); trap 'rm -rf "$tmp"' EXIT

# Menu 1: the bootable disk takes over and loads the intro.
cat > "$tmp/keys.txt" <<'EOF'
4000 down SHIFT
4100 down 1
4400 up 1
4500 up SHIFT
EOF

TO770_BASIC="$basic" TO770_KEY_SCRIPT="$tmp/keys.txt" TO770_DUMP_MS=26000 \
TO770_RENDER_DUMP="$tmp/f.bin" TO770_LINEPAL_DUMP="$tmp/lp.bin" \
"$qemu" -M to8d -bios "$bios" -drive if=none,id=fd0,format=raw,file="$disk" \
    -display none -audio none -accel tcg,one-insn-per-tb=on -icount shift=12

python3 - "$tmp/f.bin" "$tmp/lp.bin" <<'PY'
import struct, sys

frame = open(sys.argv[1], 'rb').read()
pal = struct.unpack('<%dH' % (200 * 16), open(sys.argv[2], 'rb').read())

nonblack = sum(1 for b in frame if b)
if nonblack < 3000:
    print(f"to8d demo: FAIL (blank intro frame, {nonblack} pixels)", file=sys.stderr)
    sys.exit(1)

# The intro changes one palette entry between the logo band and the scroll
# band: the per-line palettes must not all be identical.
lines = [pal[y * 16:(y + 1) * 16] for y in range(200)]
distinct = len(set(lines))
if distinct < 2:
    print(f"to8d demo: FAIL (no raster palette change, {distinct} palettes)",
          file=sys.stderr)
    sys.exit(1)
print(f"to8d demo: PASS (intro drawn, {nonblack} pixels, "
      f"{distinct} per-line palettes)")
PY
