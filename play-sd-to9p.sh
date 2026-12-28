#!/bin/sh
# Boot a .sd image with the emulated SDDRIVE controller (TO9+).
#
#   ./play-sd-to9p.sh testdata/linea/la-linea-110-monochrome_moto.sd
#
# The TO9+ is the TO8 board with the serial ACIA keyboard, so SDDRIVE works
# with the same EEPROM/SPI hardware.  The documented sequence is typed on
# the emulated keyboard:
#
#   BASIC 512  ->  POKE &HE7E7,&HD4  ->  POKE &H6081,&HD4
#              ->  EXEC &HE025 (SDDRIVE.SEL)  ->  ENTER (pick the .sd)
#              ->  RUN"AUTO.BAT" (disk image with AUTO.BAT) or EXEC &HE007
#
# The final step is typed for a disk image with AUTO.BAT, or performed by
# the TO770_CALL_MS/ADDR hook for the $E007 boot entry (bootable disk image
# or sequential stream).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$here/launcher-common.sh"
bios="${TO9P_MONITOR:-$(thomson_find to9p/monitor.rom)}"
basic="${TO9P_BASIC:-$(thomson_find to9p/basic.rom)}"
eeprom="${TO770_SDD_EEPROM:-${SDDRIVE_EEPROM:-$(thomson_find sddrive/sddrive_control.bin)}}"
selector="${TO770_SDD_SEL:-${SDDRIVE_SEL:-$(thomson_find sddrive/sddrive.sel)}}"

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
[ -e "$bios" ] && [ -e "$basic" ] || { echo "error: missing TO9+ ROMs" >&2; exit 1; }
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


# A disk-image .sd containing AUTO.BAT runs it from BASIC; bootable disk
# images and sequential streams use the SDDRIVE boot entry $E007.
# SD_AUTO=0 forces the boot entry.
sd_auto=0
if thomson_sd_auto_bat "$sd"; then
    sd_auto=1
fi


tmp=$(mktemp -d -p /dev/shm "${USER:-user}-sddrive.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

python3 - "$tmp/keys.txt" "$sd_auto" <<'PY'
import sys
keys = []
def add(t, action):
    keys.append((t, action))
def press(t, name, dur=30):
    add(t, "down " + name)
    add(t + dur, "up " + name)
# Boot menu: Shift+1 selects BASIC 512, Enter starts it.
add(2500, "down SHIFT"); add(2530, "down 1")
add(2560, "up 1"); add(2590, "up SHIFT")
add(2620, "down ENTER"); add(2650, "up ENTER")
i = 4500
def key(c):
    global i
    if c == ' ':
        press(i, "SPACE"); i += 60
    elif c == ',':
        press(i, "COMMA"); i += 60
    elif c.isdigit():
        add(i, "down SHIFT"); add(i + 30, "down " + c)
        add(i + 60, "up " + c); add(i + 70, "up SHIFT")
        i += 110
    else:
        press(i, c); i += 60
def type_line(s):
    global i
    for c in s:
        key(c)
    press(i, "ENTER"); i += 60
for line in ("POKE 59367,212", "POKE 24705,212", "EXEC 57381"):
    type_line(line)
    i += 1000
sel_ms = max(i, 12000)
add(sel_ms, "down ENTER"); add(sel_ms + 30, "up ENTER")
if len(sys.argv) > 2 and sys.argv[2] == "1":
    i = sel_ms + 2500
    def akey(name):
        global i
        press(i, name)
        i += 60
    for c in "RUN":
        akey(c)
    akey("3")                 # quote (unshifted top-row 3)
    for c in "AUTO":
        akey(c)
    add(i, "down SHIFT"); add(i + 20, "down DOT")
    add(i + 50, "up DOT"); add(i + 60, "up SHIFT")
    i += 120
    for c in "BAT":
        akey(c)
    akey("3")
    akey("ENTER")
with open(sys.argv[1], "w") as f:
    for t, action in keys:
        f.write(f"{t} {action}\n")
PY

export TO770_BASIC="$basic"
export TO770_SDD="$sd"
export TO770_SDD_EEPROM="$eeprom"
export TO770_SDD_SEL="$selector"
export TO770_KEY_SCRIPT="$tmp/keys.txt"
if [ "$sd_auto" = 1 ]; then
    unset TO770_CALL_MS TO770_CALL_ADDR || true
else
    boot_ms=${SD_BOOT_MS:-18000}
    export TO770_CALL_MS="$boot_ms"
    export TO770_CALL_ADDR="${SD_BOOT_ADDR:-E007}"
fi
shift=$(thomson_icount_shift)

state=$(thomson_state_drive to9p)
if [ -n "$state" ]; then
    set -- -drive "if=none,id=state,format=qcow2,file=$state" "$@"
fi

"$qemu" -M to9p -bios "$bios" \
    -accel tcg,one-insn-per-tb=on -icount shift=${shift},align=on -audio "$thomson_audio" "$@"
