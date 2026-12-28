#!/bin/sh
# Boot a .sd image with the emulated SDDRIVE controller (TO8D).
#
#   ./play-sd.sh testdata/linea/la-linea-110-monochrome_moto.sd
#
# The real SDDRIVE firmware (sddrive_control.bin) runs unchanged on a virtual
# AT28C64 + GAL SPI interface and reads a FAT16 card built from sddrive.sel
# and the given .sd file.  The sequence reproduced here is the documented one:
#
#   BASIC 512  ->  POKE &HE7E7,&HD4  ->  POKE &H6081,&HD4
#              ->  EXEC &HE025 (SDDRIVE.SEL)  ->  ENTER (pick the .sd)
#              ->  RUN"AUTO.BAT" (disk image with AUTO.BAT) or EXEC &HE007
#
# The last step is either typed on the emulated keyboard (AUTO.BAT) or done
# by the emulator's TO770_CALL_MS/ADDR hook (boot sector).  Everything else
# is typed on the emulated keyboard.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$here/launcher-common.sh"
bios="${TO8D_BIOS:-$(thomson_find to8/to8d.rom)}"
basic="${TO8D_BASIC:-$(thomson_find to8/basic.rom)}"
eeprom="${TO770_SDD_EEPROM:-${SDDRIVE_EEPROM:-$(thomson_find sddrive/sddrive_control.bin)}}"
selector="${TO770_SDD_SEL:-${SDDRIVE_SEL:-$(thomson_find sddrive/sddrive.sel)}}"

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
[ -e "$bios" ] && [ -e "$basic" ] || { echo "error: missing TO8 ROMs" >&2; exit 1; }
[ -e "$eeprom" ] && [ -e "$selector" ] || {
    echo "error: missing testdata/sddrive/{sddrive_control.bin,sddrive.sel}" >&2
    exit 1
}
if [ $# -lt 1 ] || [ ! -e "$1" ]; then
    echo "usage: $0 file.sd [qemu options...]" >&2
    exit 1
fi
sd=$1
shift


# A disk-image .sd containing AUTO.BAT is launched by BASIC with
# RUN"AUTO.BAT"; bootable disk images and sequential streams use the SDDRIVE
# boot entry $E007.  SD_AUTO=0 forces the boot entry.
sd_auto=0
if thomson_sd_auto_bat "$sd"; then
    sd_auto=1
fi


# Private scratch directory in RAM (0700).
tmp=$(mktemp -d -p /dev/shm "${USER:-user}-sddrive.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# Boot menu is shown after ~2.5 s; the desktop is ready ~1.5 s later.
# Each key: down, 30 ms, up, 30 ms.  Digits need SHIFT on the AZERTY layout.
i=2500
key() {
    echo "$i down $1"; echo "$((i + 30)) up $1"; i=$((i + 60))
}
type_line() {
    for c in $(printf '%s' "$1" | sed 's/./& /g'); do
        case $c in
            ' ')  key SPACE ;;
            ',')  key COMMA ;;
            [0-9])
                echo "$i down SHIFT";     echo "$((i + 30)) down $c"
                echo "$((i + 60)) up $c"; echo "$((i + 70)) up SHIFT"
                i=$((i + 110)) ;;
            *)    key "$c" ;;
        esac
    done
    key ENTER
}
{
    # The TO8D boot menu is up around 4 s; digits are shifted on AZERTY
    # (same hold as tests/to8/run_keyboard.sh).
    echo "4000 down SHIFT"; echo "4100 down 1"
    echo "4300 up 1";       echo "4400 up SHIFT"
    i=6500
    i=$((i + 1000)); type_line "POKE 59367,212"   # POKE &HE7E7,&HD4
    i=$((i + 1000)); type_line "POKE 24705,212"   # POKE &H6081,&HD4
    i=$((i + 1000)); type_line "EXEC 57381"       # EXEC &HE025: SDDRIVE.SEL
    # Wait for SDDRIVE.SEL, then pick the first (only) .sd file.
    # SDDRIVE.SEL takes a moment to load and draw its menu; ENTER before
    # then is lost by the keyboard matrix.
    sel_ms=$((i + 3000))
    [ "$sel_ms" -lt 14000 ] && sel_ms=14000
    echo "$sel_ms down ENTER"; echo "$((sel_ms + 30)) up ENTER"
    if [ "$sd_auto" = 1 ]; then
        # Back to BASIC, then RUN"AUTO.BAT": quote is unshifted 3, dot is
        # Shift+DOT on the AZERTY matrix.
        i=$((sel_ms + 2500))
        key R
        key U
        key N
        key 3
        key A
        key U
        key T
        key O
        echo "$i down SHIFT";      echo "$((i + 20)) down DOT"
        echo "$((i + 50)) up DOT"; echo "$((i + 60)) up SHIFT"
        i=$((i + 120))
        key B
        key A
        key T
        key 3
        key ENTER
    fi
} > "$tmp/keys.txt"

export TO770_BASIC="$basic"
export TO770_SDD="$sd"
export TO770_SDD_EEPROM="$eeprom"
export TO770_SDD_SEL="$selector"
export TO770_KEY_SCRIPT="$tmp/keys.txt"
if [ "$sd_auto" = 1 ]; then
    unset TO770_CALL_MS TO770_CALL_ADDR || true
else
    boot_ms=${SD_BOOT_MS:-$((sel_ms + 4000))}
    export TO770_CALL_MS="$boot_ms"
    export TO770_CALL_ADDR="${SD_BOOT_ADDR:-E007}"
fi
# TO770_SPEED is a percentage (100 = real TO8, 400 = four times faster).
# The stream pacing is in guest cycles, so changing the speed changes the
# wall-clock rate, not the video content.  Keep shift=12 (100%) to watch
# at the real TO8 speed.
shift=$(thomson_icount_shift)

state=$(thomson_state_drive to8d)
if [ -n "$state" ]; then
    set -- -drive "if=none,id=state,format=qcow2,file=$state" "$@"
fi

"$qemu" -M to8d -bios "$bios" \
    -accel tcg,one-insn-per-tb=on -icount shift=${shift},align=on -audio "$thomson_audio" "$@"
