#!/bin/sh
# Boot a real MEMO7 cartridge through the monitor and check its title screen.
#
# Uses the BLITZ cartridge from the reference emulator files (not part of the
# repository): the test is skipped when either ROM is absent.  The monitor
# shows its menu on the TO7 logo; holding "1" selects the cartridge entry.
# Timing is deterministic: -icount shift=10, dump at 3000 ms.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
monitor="$root/testdata/to770/to770.rom"
cart="$root/reference/emulators/dcto9p/software/blitz!-to7.rom"
# Hash of the rendered palette-index frame (640x200: the device renders the
# real 640-dot line, so every 320-mode dot is written twice); the previous
# value predated that raster.  check_render.py decodes the frame from the
# VRAM dump byte for byte.
title_hash=15b48d33e610a2c6f8bd40c1e30a9ce5251069713cea9de53da132157fa78ff9

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$monitor" ] || [ ! -e "$cart" ]; then
    echo "to770 cart boot: SKIP (monitor or cartridge missing)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

TO770_DUMP_MS=3000 TO770_KEYS=1 \
TO770_VRAM_DUMP="$tmp/cart.vram" TO770_RENDER_DUMP="$tmp/cart.frame" \
    "$qemu" -M to770 -bios "$monitor" -kernel "$cart" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10

got=$(sha256sum "$tmp/cart.frame" | cut -d' ' -f1)
if [ "$got" != "$title_hash" ]; then
    echo "to770 cart boot: screen hash $got, expected $title_hash" >&2
    exit 1
fi
python3 "$here/check_render.py" "$tmp/cart.vram" "$tmp/cart.frame" >/dev/null

echo "to770 cart boot: PASS (BLITZ title screen via MEMO7)"
