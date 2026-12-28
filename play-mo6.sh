#!/bin/sh
# Boot the Thomson MO6.
#   ./play-mo6.sh                (internal ROM)
#   ./play-mo6.sh cart.rom       (insert a MO5-compatible cartridge)
#   ./play-mo6.sh tape.k7        (insert a cassette)
#
# The ROM is the 64 KB internal set from a MAME `mo6` romset:
# basic1.iw01 (32 KB) then basic128.iw02 (32 KB), concatenated into
# testdata/mo6/basic.rom (docs/roms.md).
#
# The machine boots to its menu (MO6 / RAM 128K / three entry lines), takes
# keys, and both entries start: "1" gives BASIC 128, "2" gives BASIC 1.0
# 
#
# TO770_SPEED works as in the other launchers (100 = real MO6 speed).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$here/launcher-common.sh"
bios="${MO6_BASIC:-$(thomson_find mo6/basic.rom)}"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
[ -e "$bios" ] || {
    echo "error: missing $bios (MAME mo6.zip: basic1.iw01 + basic128.iw02," \
         "see docs/roms.md)" >&2
    exit 1
}


# A .k7 image is a cassette: give it to the tape device.
case "${1:-}" in
    *.k7|*.K7) export TO770_K7="$1"; shift ;;
esac

cart=
if [ $# -gt 0 ] && [ "${1#-}" = "$1" ]; then
    [ -e "$1" ] || { echo "error: missing cartridge $1" >&2; exit 1; }
    cart=$1
    shift
fi
if [ -n "$cart" ]; then
    set -- -kernel "$cart" "$@"
fi

# TO770_SPEED is a percentage (100 = real MO6 speed, 400 = four times faster).
shift_ns=$(thomson_icount_shift)

echo "note: MO6 menu; press 1 for BASIC 128, 2 for BASIC 1.0" >&2
state=$(thomson_state_drive mo6)
if [ -n "$state" ]; then
    set -- -drive "if=none,id=state,format=qcow2,file=$state" "$@"
fi

exec "$qemu" -M mo6 -bios "$bios" \
    -accel tcg,one-insn-per-tb=on -icount shift=${shift_ns},align=on -audio "$thomson_audio" "$@"
