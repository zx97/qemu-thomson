#!/bin/sh
# Load the reference MO5 cassette (Pulsar II, DCMOTO .k7) through the ROM
# and run the game's own second-stage loader.
#
# This is the regression test for the wire model in hw/thomson/cassette.c:
# the MO5 deserialiser ($F168) is a differential decoder that expects an
# edge at every bit boundary plus a mid-bit edge for a 1, eight bits per
# byte MSB first and sixteen 0x01 leader bytes before each block.
#
# The ROM is user-provided (testdata/, git-ignored) and the tape comes from
# the Pulsar II page, so the test skips when either is absent.
#
# What is checked, without any screen OCR:
#   * the loader completes the six ROM blocks ($F11E matches $3C, $F167
#     returns), which means every checksum of the file was validated by
#     the ROM;
#   * after EXEC the game's loader reads its private region and paints the
#     title screen (many non-zero pixels and several palette colours).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/mo5/basic.rom"
tape="$root/testdata/mo5/pulsar-2_mo5.k7"
blocks=6

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ] || [ ! -e "$tape" ]; then
    echo "mo5 cassette: SKIP (need $rom and $tape)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

# LOADM"PULSAR2" then RETURN, then EXEC and RETURN after the load ends.
# Keys are held 60 ms, the ROM scans at 50 Hz.
cat > "$tmp/keys" <<'EOF'
2000 down L
2060 up L
2120 down O
2180 up O
2240 down A
2300 up A
2360 down D
2420 up D
2480 down M
2540 up M
2600 down SHIFT
2640 down 2
2700 up 2
2740 up SHIFT
2800 down P
2860 up P
2920 down U
2980 up U
3040 down L
3100 up L
3160 down S
3220 up S
3280 down A
3340 up A
3400 down R
3460 up R
3520 down 2
3580 up 2
3640 down SHIFT
3680 down 2
3740 up 2
3780 up SHIFT
3840 down ENTER
3900 up ENTER
16000 down E
16060 up E
16120 down X
16180 up X
16240 down E
16300 up E
16360 down C
16420 up C
16480 down ENTER
16540 up ENTER
EOF

TO770_K7="$tape" TO770_KEY_SCRIPT="$tmp/keys" \
TO770_TRACE_PCS=F11E,F167 \
TO770_DUMP_MS=24000 TO770_RENDER_DUMP="$tmp/frame" \
    "$qemu" -M mo5 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10 > "$tmp/log" 2>&1

reads=$(grep -c 'pc=f167' "$tmp/log" || true)
if [ "$reads" -lt "$blocks" ]; then
    echo "mo5 cassette: only $reads/$blocks blocks read" >&2
    tail -20 "$tmp/log" >&2
    exit 1
fi

# The Pulsar II title screen: 8 palette indices, ~28k non-black pixels.
# The waiting screen (loader stuck) has 5 colours and ~4k pixels; a BASIC
# prompt has 2 colours.
python3 - "$tmp/frame" <<'PY'
import sys
from collections import Counter
d = open(sys.argv[1], 'rb').read()
c = Counter(d)
nonzero = sum(v for k, v in c.items() if k != 0)
if len(c) < 6 or nonzero < 15000:
    sys.exit("mo5 cassette: frame does not show the game title "
             "(distinct=%d, nonzero=%d)" % (len(c), nonzero))
PY

echo "mo5 cassette: PASS ($reads blocks read, game title displayed)"
