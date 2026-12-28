#!/bin/sh
# Boot an .sd image on the MO5 through the real SDDISK controller EPROM
# and the SDMOTO interface (bit-banged SPI on PIA1 port A).
#
# Chain exercised end to end:
#   * SDDISK EPROM in the extension window $A000-$A7BF;
#   * SDMOTO on PIA1 port A: PA5=SCK, PA6=MOSI, PA7=MISO;
#   * virtual SD card (FAT16 built from sddisk.sel + one .sd file);
#   * SDDISK firmware: SD init, FAT lookup, selector load, floppy
#     simulation (track/sector reads) and the SDMOTO bit-bang routines;
#   * sddisk.sel (menu), then the Disk BASIC 1.0 boot sector of
#     dos-3.5_mo5.sd;
#   * cat_sddisk.sd: streaming video demo that clocks SDMOTO itself.
#
# The ROMs and .sd images are user-provided (testdata/, git-ignored).
# The test skips when the mandatory ones are absent; the streaming check
# runs only when cat_sddisk.sd is present.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/mo5/basic.rom"
sdrom="$root/testdata/sddisk/sddisk_rom.bin"
sdsel="$root/testdata/sddisk/sddisk.sel"
dos_sd="$root/testdata/sddisk/dos-3.5_mo5.sd"
cat_sd="$root/testdata/sddisk/cat_sddisk.sd"
# Disk BASIC frames: "3\"5 Disk BASIC 1.0 / Copyright (c) Microsoft 1986 / OK".
# The cursor blinks on the 50 Hz tick, so both phases are accepted.
dos_hash_off=01cd271b561fe0fa7ffa53cd3eb102b2b76dd0df2b217bc91e50572bbb40bb58
dos_hash_on=77dd0620edab8c850894855416c37bbed143eff7a3655c4c7431d417f9a35219

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ] || [ ! -e "$sdrom" ] || [ ! -e "$sdsel" ] || \
   [ ! -e "$dos_sd" ]; then
    echo "mo5 sd: SKIP (need basic.rom, sddisk_rom.bin, sddisk.sel and dos-3.5_mo5.sd)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

common_run() {
    # $1 = .sd image, $2 = key script, $3 = dump ms, $4 = output frame
    TO770_EXT="$sdrom" TO770_SDMOTO="$1" TO770_SDMOTO_SEL="$sdsel" \
    TO770_KEY_SCRIPT="$2" TO770_DUMP_MS="$3" TO770_RENDER_DUMP="$4" \
        "$qemu" -M mo5 -bios "$rom" -display none -audio none \
        -accel tcg,one-insn-per-tb=on -icount shift=10 > "$tmp/log" 2>&1
}

# 1. The selector menu draws without key input: white background, black
#    selection bar and cyan hint line (3 palette indices).
TO770_EXT="$sdrom" TO770_SDMOTO="$dos_sd" TO770_SDMOTO_SEL="$sdsel" \
TO770_DUMP_MS=6000 TO770_RENDER_DUMP="$tmp/menu.frame" \
    "$qemu" -M mo5 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10 > "$tmp/log" 2>&1
python3 - "$tmp/menu.frame" <<'PY'
import sys
from collections import Counter
d = open(sys.argv[1], 'rb').read()
c = Counter(d)
if len(c) != 3 or c.get(7, 0) < 100000 or c.get(0, 0) < 5000 or c.get(6, 0) < 500:
    sys.exit("mo5 sd: selector menu not displayed (%r)" % (c,))
PY

# Select the second file (DOWN then ENTER) and let Disk BASIC boot.
cat > "$tmp/keys" <<'EOF'
5000 down DOWN
5060 up DOWN
5400 down ENTER
5460 up ENTER
EOF
common_run "$dos_sd" "$tmp/keys" 15000 "$tmp/dos.frame"
got=$(sha256sum "$tmp/dos.frame" | cut -d' ' -f1)
case "$got" in
    "$dos_hash_off"|"$dos_hash_on") ;;
    *)
        echo "mo5 sd: Disk BASIC frame $got, expected $dos_hash_off or $dos_hash_on" >&2
        tail -20 "$tmp/log" >&2
        exit 1
        ;;
esac

result="mo5 sd: PASS (selector, Disk BASIC 1.0 from .sd"

# 2. SDDISK streaming video demo (SDMOTO clocked by the demo itself).
if [ -e "$cat_sd" ]; then
    common_run "$cat_sd" "$tmp/keys" 25000 "$tmp/cat.frame"
    # The streamed picture advances every video frame, so the rendered
    # frame at 25 s differs by a few pixels depending on when the vblank
    # flush lands relative to the streamer's next write.  Check the picture
    # content (monochrome, mostly white, non-blank) instead of a hash.
    if ! python3 - "$tmp/cat.frame" <<'PY'
import sys
from collections import Counter
d = open(sys.argv[1], "rb").read()
if len(d) != 128000:
    sys.exit("mo5 sd: streaming frame size %d" % len(d))
c = Counter(d)
if len(c) != 2 or c.get(7, 0) < 100000 or c.get(0, 0) < 1000:
    sys.exit("mo5 sd: streaming demo frame %r" % (c,))
PY
    then
        tail -20 "$tmp/log" >&2
        exit 1
    fi
    result="$result, cat_sddisk.sd stream"
fi

echo "$result)"
