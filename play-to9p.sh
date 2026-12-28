#!/bin/sh
# Boot the Thomson TO9+.
#   ./play-to9p.sh                 (boot menu)
#   ./play-to9p.sh disk.fd         (attach a floppy image)
#   ./play-to9p.sh file.sap        (boot it via the Pukall .sap container)
#   ./play-to9p.sh file.sd         (boot it through SDDRIVE, see play-sd-to9p.sh)
#
# The TO9+ is the TO8 board with the detached serial (ACIA) keyboard: same
# video, same THMFC1 floppy controller, same 512 KB.  In the menu, Shift+1
# starts BASIC 512 (the matrix position is '* 1', the AZERTY legend).  Its ROMs are
# user-provided, extracted from a MAME `to9p` romset (testdata/ is
# git-ignored, see docs/roms.md):
#
#   monitor.iw12                  -> testdata/to9p/monitor.rom   (16 KB)
#   basic512.iw13 + basic1.iw14   -> testdata/to9p/basic.rom     (64 KB)
#
# TO770_SPEED works as in the other launchers (100 = real TO8-class speed).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$here/launcher-common.sh"
bios="${TO9P_MONITOR:-$(thomson_find to9p/monitor.rom)}"
basic="${TO9P_BASIC:-$(thomson_find to9p/basic.rom)}"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
[ -e "$bios" ] || {
    echo "error: missing $bios (MAME to9p.zip: monitor.iw12)" >&2
    exit 1
}
[ -e "$basic" ] || {
    echo "error: missing $basic (MAME to9p.zip: basic512.iw13 + basic1.iw14)" >&2
    exit 1
}


disk=""
if [ $# -gt 0 ] && [ "${1#-}" = "$1" ] && [ -e "$1" ]; then
    disk=$1
    shift
fi

case "$disk" in
    *.sd|*.SD)
        exec "$here/play-sd-to9p.sh" "$disk" "$@"
        ;;
esac

drive=
if [ -n "$disk" ]; then
    case "$disk" in
        *.sap|*.SAP) fmt=sap ;;
        *)           fmt=raw ;;
    esac
    drive="-drive if=none,id=fd0,format=$fmt,file=$disk"
fi

# TO770_SPEED is a percentage (100 = real TO9+ speed, 400 = four times faster).
shift_ns=$(thomson_icount_shift)

# shellcheck disable=SC2086
state=$(thomson_state_drive to9p)
if [ -n "$state" ]; then
    set -- -drive "if=none,id=state,format=qcow2,file=$state" "$@"
fi

exec env TO770_BASIC="$basic" "$qemu" -M to9p -bios "$bios" \
    $drive \
    -accel tcg,one-insn-per-tb=on -icount shift=${shift_ns},align=on -audio "$thomson_audio" "$@"
