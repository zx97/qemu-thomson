#!/bin/sh
# Boot the Thomson TO7/70.
#   ./play-to770.sh                (monitor prompt)
#   ./play-to770.sh cart.rom       (insert a MEMO7 cartridge)
#   ./play-to770.sh tape.k7        (insert a cassette; needs the BASIC 1.0
#                                   cartridge to LOAD: give basic.m7 next)
#
# The monitor is the 4 KB TO7/70 ROM (MAME to770.i29, CRC 1ede9310) in
# testdata/to770/to770.rom.  A cartridge is mapped at $0000-$3FFF; its file
# may hold up to four 16 KB banks, selected by a read of $0000-$0003.
#
# TO770_SPEED works as in the other launchers (100 = real TO7/70 speed).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$here/launcher-common.sh"
monitor="${TO770_ROM:-$(thomson_find to770/to770.rom)}"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
[ -e "$monitor" ] || {
    echo "error: missing $monitor (MAME to770.zip: to770.i29)" >&2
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

# TO770_SPEED is a percentage (100 = real TO7/70 speed, 400 = four times faster).
shift_ns=$(thomson_icount_shift)

state=$(thomson_state_drive to770)
if [ -n "$state" ]; then
    set -- -drive "if=none,id=state,format=qcow2,file=$state" "$@"
fi

exec "$qemu" -M to770 -bios "$monitor" \
    -accel tcg,one-insn-per-tb=on -icount shift=${shift_ns},align=on -audio "$thomson_audio" "$@"
