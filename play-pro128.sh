#!/bin/sh
# Boot the Olivetti Prodest PC 128.
#   ./play-pro128.sh                (internal ROM)
#   ./play-pro128.sh cart.rom       (insert a MO5-compatible cartridge)
#   ./play-pro128.sh tape.k7        (insert a cassette)
#
# The ROM is the 64 KB internal set from a MAME `pro128` romset:
# pro128.iw01 (32 KB) then basico.iw02 (32 KB), concatenated into
# testdata/pro128/basic.rom (docs/roms.md).
#
# The PC 128 is the MO6 board with the Italian Olivetti ROMs and a QWERTY
# keyboard.  It boots to its menu (Olivetti PRODEST PC 128 / RAM 128K),
# and both entries start: "1" gives SIMIV BASIC 128, "2" gives SIMIV
# BASIC 1.0 
#
# TO770_SPEED works as in the other launchers (100 = real PC 128 speed).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$here/launcher-common.sh"
bios="${PRO128_BASIC:-$(thomson_find pro128/basic.rom)}"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
[ -e "$bios" ] || {
    echo "error: missing $bios (MAME pro128.zip: pro128.iw01 + basico.iw02," \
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

# TO770_SPEED is a percentage (100 = real PC 128 speed, 400 = four times faster).
shift_ns=$(thomson_icount_shift)

echo "note: PC 128 menu; press 1 for SIMIV BASIC 128, 2 for SIMIV BASIC 1.0" >&2
state=$(thomson_state_drive pro128)
if [ -n "$state" ]; then
    set -- -drive "if=none,id=state,format=qcow2,file=$state" "$@"
fi

exec "$qemu" -M pro128 -bios "$bios" \
    -accel tcg,one-insn-per-tb=on -icount shift=${shift_ns},align=on -audio "$thomson_audio" "$@"
