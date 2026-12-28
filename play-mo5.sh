#!/bin/sh
# Boot the Thomson MO5.
#   ./play-mo5.sh                (BASIC 1.0 prompt)
#   ./play-mo5.sh tape.k7        (insert a cassette)
#   ./play-mo5.sh disk.fd        (boot a 5.25" .fd through CD90-640)
#
# The ROM is the 16 KB MO5 BASIC/monitor dump from a MAME romset
# (mo5.zip: mo5.i04, CRC 237c60bf).  A .fd image loads the CD 90-640
# controller ROM (MAME mo5.zip: cd90-640.rom, CRC 5114c0a5, in
# testdata/mo5/).  The cassette device is present (TO770_K7, see
# docs/roms.md).
#
# TO770_SPEED works as in the other launchers (100 = real MO5 speed).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$here/launcher-common.sh"
bios="${MO5_BASIC:-$(thomson_find mo5/basic.rom)}"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
[ -e "$bios" ] || {
    echo "error: missing $bios (MAME mo5.zip: mo5.i04, see docs/roms.md)" >&2
    exit 1
}

# A .k7 image is a cassette; a .fd image is a CD 90-640 floppy.
drive=
case "${1:-}" in
    *.k7|*.K7)
        export TO770_K7="$1"
        shift
        ;;
    *.fd|*.FD)
        disk="$1"
        shift
        export TO770_EXT="${TO770_EXT:-${CD90_640_ROM:-$(thomson_find mo5/cd90-640.rom)}}"
        drive="-drive if=none,id=fd0,format=raw,file=$disk"
        ;;
esac


# TO770_SPEED is a percentage (100 = real MO5 speed, 400 = four times faster).
shift_ns=$(thomson_icount_shift)

state=$(thomson_state_drive mo5)
if [ -n "$state" ]; then
    set -- -drive "if=none,id=state,format=qcow2,file=$state" "$@"
fi

exec "$qemu" -M mo5 -bios "$bios" $drive \
    -accel tcg,one-insn-per-tb=on -icount shift=${shift_ns},align=on -audio "$thomson_audio" "$@"
