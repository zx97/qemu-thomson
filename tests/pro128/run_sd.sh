#!/bin/sh
# Boot an .sd image on the PC 128 through the real SDDISK controller EPROM
# and the SDMOTO interface.
#
# The PC 128 needs the external controller EPROM window at $A000-$A7BF, then
# the same SDMOTO bit-bang on PIA1 port A as the MO5.  Keys: '2' starts
# BASIC 1.0; the selector appears; DOWN+ENTER mounts dos-3.5_mo5.sd and
# boots its Disk BASIC 1.0 boot sector.
#
# The ROMs and .sd images are user-provided (testdata/, git-ignored).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/pro128/basic.rom"
sdrom="$root/testdata/sddisk/sddisk_rom.bin"
sdsel="$root/testdata/sddisk/sddisk.sel"
dos_sd="$root/testdata/sddisk/dos-3.5_mo5.sd"
# PC 128 Disk BASIC frame ("3\"5 Disk BASIC 1.0 ... OK").  The cursor blinks
# on the 50 Hz tick, so both phases are accepted: with the cursor off the
# frame is exactly the same as the MO5 one; with it on, 16 pixels differ.
dos_hash_off=01cd271b561fe0fa7ffa53cd3eb102b2b76dd0df2b217bc91e50572bbb40bb58
dos_hash_on=77dd0620edab8c850894855416c37bbed143eff7a3655c4c7431d417f9a35219

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ] || [ ! -e "$sdrom" ] || [ ! -e "$sdsel" ] || \
   [ ! -e "$dos_sd" ]; then
    echo "pro128 sd: SKIP (need basic.rom, sddisk_rom.bin, sddisk.sel and dos-3.5_mo5.sd)"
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
    echo "pro128 sd: SKIP (ROM halves are $crcs, not MAME pro128/basico)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

cat > "$tmp/keys" <<'EOF'
4000 down 2
4500 up 2
8000 down DOWN
8060 up DOWN
8400 down ENTER
8460 up ENTER
EOF

TO770_BASIC="$rom" TO770_EXT="$sdrom" TO770_SDMOTO="$dos_sd" \
TO770_SDMOTO_SEL="$sdsel" TO770_KEY_SCRIPT="$tmp/keys" \
TO770_DUMP_MS=16000 TO770_RENDER_DUMP="$tmp/frame" \
    "$qemu" -M pro128 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10 > "$tmp/log" 2>&1

got=$(sha256sum "$tmp/frame" | cut -d' ' -f1)
case "$got" in
    "$dos_hash_off"|"$dos_hash_on") ;;
    *)
        echo "pro128 sd: Disk BASIC frame $got, expected $dos_hash_off or $dos_hash_on" >&2
        tail -20 "$tmp/log" >&2
        exit 1
        ;;
esac

echo "pro128 sd: PASS (SDDISK + SDMOTO boot Disk BASIC 1.0 from .sd)"
