#!/bin/sh
# Boot a 5.25" .fd image on the MO5 through the real CD 90-640 controller
# EPROM (MAME cd90-640.rom, CRC 5114c0a5) and the WD1770 model.
#
# Chain exercised end to end:
#   * CD 90-640 EPROM in the extension window $A000-$A7BF;
#   * WD1770 registers at $A7D0-$A7D3 and control latch at $A7D8;
#   * restore, seek, step, read-address, read-sector, force-interrupt,
#     including the ROM's index-pulse rotation-speed check;
#   * dos-5p25-mo5.fd boot sector loads MO5 Disk BASIC 1.1 (160 KB
#     single-sided 40-track image, 16 x 256-byte sectors).
#
# The ROM and disk image are user-provided (testdata/, git-ignored).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/mo5/basic.rom"
fdc_rom="$root/testdata/mo5/cd90-640.rom"
disk="$root/testdata/mo5/dos-5p25-mo5.fd"
# "MO5 Disk BASIC 1.1 / Copyright (c) Microsoft 1985 / OK"; the cursor
# blinks on the 50 Hz tick, so both phases are accepted.
hash_a=573a24e91429678a5bc817d2f6dca581af7807ca7f360a6db114d6792e764a80
hash_b=f8ca9e044881557c523864808306ef869c84263a34f4fa5e02b50e6fe174a0d9

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ] || [ ! -e "$fdc_rom" ] || [ ! -e "$disk" ]; then
    echo "mo5 fd: SKIP (need basic.rom, cd90-640.rom and dos-5p25-mo5.fd)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

TO770_EXT="$fdc_rom" TO770_DUMP_MS=4000 TO770_RENDER_DUMP="$tmp/frame" \
    "$qemu" -M mo5 -bios "$rom" \
    -drive if=none,id=fd0,format=raw,file="$disk" \
    -display none -audio none -accel tcg,one-insn-per-tb=on -icount shift=10 \
    > "$tmp/log" 2>&1

got=$(sha256sum "$tmp/frame" | cut -d' ' -f1)
case "$got" in
    "$hash_a"|"$hash_b") ;;
    *)
        echo "mo5 fd: Disk BASIC frame $got, expected $hash_a or $hash_b" >&2
        tail -20 "$tmp/log" >&2
        exit 1
        ;;
esac

echo "mo5 fd: PASS (CD 90-640 + WD1770 boot MO5 Disk BASIC 1.1 from .fd)"
