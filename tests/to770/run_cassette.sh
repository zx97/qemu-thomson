#!/bin/sh
# TO7/70 cassette (M1): load a real .k7 tape through the monitor's K7$
# routine, frammed at 900 baud as the LEP demodulated stream:
#   start bit 0, 8 data bits LSB first, 2 stop bits 1.
# The monitor reads PRC bit 7 ($E7C3) and the PIA0 CA2 line runs the motor.
# The BASIC 1.0 cartridge (MAME mb 90.001.bin, CRC 56d03129) provides LOAD.
#
# Uses the Enigmatika cassette from the reference DCTO9P tree (not shipped)
# and the user-provided BASIC cartridge; skipped when either is absent.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
monitor="$root/testdata/to770/to770.rom"
basic="$root/testdata/to770/basic.m7"
tape="$root/reference/emulators/dcto9p/software/enigmatika1-to7.k7"

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$monitor" ] || [ ! -e "$basic" ]; then
    echo "to770 cassette: SKIP (need monitor and BASIC cartridge in testdata/to770/)"
    exit 0
fi
if [ ! -e "$tape" ]; then
    echo "to770 cassette: SKIP (Enigmatika reference .k7 missing)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

# Boot BASIC 1.0 from the cartridge ("1" in the monitor menu), then LOAD"".
# The quote is Shift+2 on the TO7/70 AZERTY keyboard.
python3 - "$tmp/keys" <<'PY'
import sys
keys = []
def key(t, name, dur=60):
    keys.append((t, "down " + name))
    keys.append((t + dur, "up " + name))
key(1000, "1")
t = 3500
for name in ("L", "O", "A", "D"):
    key(t, name); t += 120
for _ in range(2):
    keys.append((t, "down SHIFT")); keys.append((t + 20, "down 2"))
    keys.append((t + 80, "up 2")); keys.append((t + 100, "up SHIFT"))
    t += 200
key(t, "ENTER")
with open(sys.argv[1], "w") as f:
    for when, action in keys:
        f.write(f"{when} {action}\n")
PY

TO770_K7="$tape" TO770_KEY_SCRIPT="$tmp/keys" \
TO770_DUMP_MS=14000 TO770_SAVE_RAM="$tmp/ram.bin" \
TO770_VRAM_DUMP="$tmp/v.bin" TO770_RENDER_DUMP="$tmp/f.bin" \
    "$qemu" -M to770 -bios "$monitor" -kernel "$basic" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10 > "$tmp/log" 2>&1

python3 - "$tmp/ram.bin" "$tmp/f.bin" <<'PY'
import sys
ram = open(sys.argv[1], "rb").read()
frame = open(sys.argv[2], "rb").read()
if b"LE PORTRAIT DE SON PERE" not in ram or b"ENNEMIS MORTELS" not in ram:
    sys.exit("to770 cassette: the reference file was not loaded into RAM")
# The BASIC "Found: D" / OK screen: many glyph pixels, not a blank screen.
if sum(1 for b in frame if b) < 300:
    sys.exit("to770 cassette: screen is blank after LOAD")
PY

echo "to770 cassette: PASS (BASIC LOAD\"\" reads the 900-baud .k7 through K7\$)"
