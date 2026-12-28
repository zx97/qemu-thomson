#!/bin/sh
# Boot the Thomson TO8D.
#   ./play-to8d.sh                 (boot menu; Shift+1 = BASIC 512)
#   ./play-to8d.sh disk.fd         (attach a floppy image)
#   ./play-to8d.sh file.sd         (boot it through the emulated SDDRIVE)
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$here/launcher-common.sh"
bios="${TO8D_BIOS:-$(thomson_find to8/to8d.rom)}"
basic="${TO8D_BASIC:-$(thomson_find to8/basic.rom)}"
demo="${HCL_DISK:-$(thomson_find hcl-mega-demo/hcl-mega-demo_to8.fd)}"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
[ -e "$bios" ] || { echo "error: missing $bios" >&2; exit 1; }

# A .sd image is not a floppy: boot it through the SDDRIVE controller.
case "${1:-}" in
    *.sd|*.SD) exec "$here/play-sd.sh" "$@" ;;
esac

disk=""
if [ $# -gt 0 ] && [ "${1#-}" = "$1" ] && [ -e "$1" ]; then
    disk=$1
    shift
fi

drive=
if [ -n "$disk" ]; then
    case "$disk" in
        *.sap|*.SAP) fmt=sap ;;
        *)           fmt=raw ;;
    esac
    drive="-drive if=none,id=fd0,format=$fmt,file=$disk"
fi

# TO770_SPEED is a percentage (100 = real TO8, 400 = four times faster).
# Each instruction advances the guest clock by 2^shift ns; shift=12 is
# about 4.06 cycles at 1 MHz.  Keep one-insn-per-tb: the CPU's cycle
# counter (used by the raster and the SDVideo pacing) needs it.
shift=$(thomson_icount_shift)

# shellcheck disable=SC2086
state=$(thomson_state_drive to8d)
if [ -n "$state" ]; then
    set -- -drive "if=none,id=state,format=qcow2,file=$state" "$@"
fi

exec env TO770_BASIC="$basic" "$qemu" -M to8d -bios "$bios" \
    $drive \
    -accel tcg,one-insn-per-tb=on -icount shift=${shift},align=on -audio "$thomson_audio" "$@"
