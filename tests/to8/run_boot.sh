#!/bin/sh
# TO8D boot: the BIOS must reach its menu (TO8D / BASIC 512 / ...).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
bios="$root/testdata/to8/to8d.rom"
basic="$root/testdata/to8/basic.rom"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$bios" ] || [ ! -e "$basic" ]; then
    echo "to8d boot: SKIP (BIOS or BASIC missing)"; exit 0
fi
tmp=$(mktemp -d -p /dev/shm); trap 'rm -rf "$tmp"' EXIT
TO770_BASIC="$basic" TO770_DUMP_MS=2000 TO770_VRAM_DUMP="$tmp/v.bin" \
TO770_RENDER_DUMP="$tmp/f.bin" "$qemu" -M to8d -bios "$bios" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10
# menu screen: blue background, many glyph pixels
nz=$(python3 -c "d=open('$tmp/f.bin','rb').read(); print(sum(1 for b in d if b))")
if [ "$nz" -lt 5000 ]; then
    echo "to8d boot: FAIL (blank screen, $nz non-zero)" >&2; exit 1
fi
echo "to8d boot: PASS (menu, $nz non-zero pixels)"
