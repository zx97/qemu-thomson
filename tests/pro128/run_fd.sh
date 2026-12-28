#!/bin/sh
# Boot a 5.25" .fd image on the PC 128 through the real CD 90-640 controller
# EPROM and the WD1770 model (the PC 128 maps the external controller EPROM at
# $A000-$A7BF like the MO5).
#
# Keys: '2' starts BASIC 1.0, which calls the extension boot entry and runs
# the dos-5p25-mo5.fd Disk BASIC 1.1 boot sector.
#
# The ROMs and disk image are user-provided (testdata/, git-ignored).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/pro128/basic.rom"
fdc_rom="$root/testdata/mo5/cd90-640.rom"
disk="$root/testdata/mo5/dos-5p25-mo5.fd"
# "MO5 Disk BASIC 1.1 / Copyright (c) Microsoft 1985 / OK"; both cursor
# blink phases accepted.
hash_a=573a24e91429678a5bc817d2f6dca581af7807ca7f360a6db114d6792e764a80
hash_b=f8ca9e044881557c523864808306ef869c84263a34f4fa5e02b50e6fe174a0d9

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ] || [ ! -e "$fdc_rom" ] || [ ! -e "$disk" ]; then
    echo "pro128 fd: SKIP (need basic.rom, cd90-640.rom and dos-5p25-mo5.fd)"
    exit 0
fi
crcs=$(python3 - "$rom" <<'PY'
import sys, zlib
d = open(sys.argv[1], 'rb').read()
if len(d) < 0x10000:
    print('short')
else:
    print('%08x %08x' % (zlib.crc32(d[:0x8000]) & 0xffffffff,
                         zlib.crc32(d[0x8000:0x10000]) & 0xffffffff))
PY
)
if [ "$crcs" != "c5896603 7c9a0174" ]; then
    echo "pro128 fd: SKIP (ROM halves are $crcs, not MAME pro128/basico)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

printf '4000 down 2\n4500 up 2\n' > "$tmp/keys"

TO770_BASIC="$rom" TO770_EXT="$fdc_rom" TO770_KEY_SCRIPT="$tmp/keys" \
TO770_DUMP_MS=12000 TO770_RENDER_DUMP="$tmp/frame" \
    "$qemu" -M pro128 -bios "$rom" \
    -drive if=none,id=fd0,format=raw,file="$disk" \
    -display none -audio none -accel tcg,one-insn-per-tb=on -icount shift=10 \
    > "$tmp/log" 2>&1

got=$(sha256sum "$tmp/frame" | cut -d' ' -f1)
case "$got" in
    "$hash_a"|"$hash_b") ;;
    *)
        echo "pro128 fd: Disk BASIC frame $got, expected $hash_a or $hash_b" >&2
        tail -20 "$tmp/log" >&2
        exit 1
        ;;
esac

echo "pro128 fd: PASS (CD 90-640 + WD1770 boot Disk BASIC 1.1 from .fd)"
