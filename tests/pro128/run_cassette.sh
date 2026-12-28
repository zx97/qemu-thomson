#!/bin/sh
# Boot the PC 128, load the Pulsar II BASIC loader from cassette and run it.
#
# The cassette device is shared with the MO5; on the
# PC 128 the PRA mixes the output latch with the cassette input on bit 7 and
# the SIMIV BASIC 128 loader chains to the binary file after the 4 s gap
# recorded by the reference tape.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/pro128/basic.rom"
tape="$root/testdata/mo6/pulsar-2_mo6.k7"

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ] || [ ! -e "$tape" ]; then
    echo "pro128 cassette: SKIP (need $rom and $tape)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

# 1 = SIMIV BASIC 128, LOAD"PULSAR" then RUN.  The PC 128 has a QWERTY
# keyboard: the quote is SHIFT+2 and A sits at the US Q position, which
# the tool's AZERTY-named script calls "Q".
cat > "$tmp/keys" <<'EOF'
4000 down 1
4060 up 1
6000 down L
6060 up L
6120 down O
6180 up O
6240 down Q
6300 up Q
6360 down D
6420 up D
6480 down SHIFT
6520 down 2
6580 up 2
6620 up SHIFT
6680 down P
6740 up P
6800 down U
6860 up U
6920 down L
6980 up L
7040 down S
7100 up S
7160 down Q
7220 up Q
7280 down R
7340 up R
7400 down SHIFT
7440 down 2
7500 up 2
7540 up SHIFT
7600 down ENTER
7660 up ENTER
12000 down R
12060 up R
12120 down U
12180 up U
12240 down N
12300 up N
12360 down ENTER
12420 up ENTER
EOF

TO770_K7="$tape" TO770_KEY_SCRIPT="$tmp/keys" \
TO770_DUMP_MS=50000 TO770_RENDER_DUMP="$tmp/frame" \
    "$qemu" -M pro128 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10 > "$tmp/log" 2>&1

if grep -q 'undefined opcode' "$tmp/log"; then
    echo "pro128 cassette: undefined opcode while loading" >&2
    tail -10 "$tmp/log" >&2
    exit 1
fi

python3 - "$tmp/frame" <<'PY'
import sys
from collections import Counter
d = open(sys.argv[1], 'rb').read()
c = Counter(d)
nonzero = sum(v for k, v in c.items() if k != 0)
if len(c) < 6 or nonzero < 15000:
    sys.exit("pro128 cassette: frame does not show the game title "
             "(distinct=%d, nonzero=%d)" % (len(c), nonzero))
PY

echo "pro128 cassette: PASS (Pulsar II title screen)"
