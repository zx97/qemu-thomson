#!/bin/sh
# Boot the real MO5 BASIC ROM and exercise the keyboard.
#
# The ROM is the user's (testdata/, git-ignored): the test is skipped when it
# is absent.  Timing is deterministic: virtual clock with -icount shift=10
# (~1 us per instruction, a 1 MHz 6809).
#
# The rendered frame holds palette indices (640x200: every MO5 dot is drawn
# twice).  The keyboard case holds the "1" key from reset; the ROM's IRQ
# handler scans the key matrix at 50 Hz and echoes the digit, so the frame
# differs from the bare boot screen in a deterministic way.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/mo5/basic.rom"
boot_hash=d362fc18455a53f11bf38272fcbd3bbd02b435f67646834be7569f64dee34aff
key1_hash=6fc605987f65135552105ab65a570df7f2d7420a7b1bdfe7d547470ab05940bb
shift2_hash=3c17c17d7a90d1d989b537d3f71346bdfb2126e3008f0770c635f11ba2a2bd09

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ]; then
    echo "mo5 boot: SKIP (no $rom)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

run() {
    keys=$1
    name=$2
    TO770_DUMP_MS=3000 TO770_KEYS="$keys" \
    TO770_RENDER_DUMP="$tmp/$name.frame" \
        "$qemu" -M mo5 -bios "$rom" -display none -audio none \
        -accel tcg,one-insn-per-tb=on -icount shift=10
}

run "" boot
got=$(sha256sum "$tmp/boot.frame" | cut -d' ' -f1)
if [ "$got" != "$boot_hash" ]; then
    echo "mo5 boot: screen hash $got, expected $boot_hash" >&2
    exit 1
fi

run "1" key1
got=$(sha256sum "$tmp/key1.frame" | cut -d' ' -f1)
if [ "$got" != "$key1_hash" ]; then
    echo "mo5 boot: key-1 screen hash $got, expected $key1_hash" >&2
    exit 1
fi

# Both Shift keys must reach the matrix: SHIFT+2 is the quote character on
# the MO5 number row (digits are unshifted).
for keys in "SHIFT,2" "SHIFT_R,2"; do
    run "$keys" shift2
    got=$(sha256sum "$tmp/shift2.frame" | cut -d' ' -f1)
    if [ "$got" != "$shift2_hash" ]; then
        echo "mo5 boot: Shift+2 screen hash $got ($keys), expected $shift2_hash" >&2
        exit 1
    fi
done

echo "mo5 boot: PASS (BASIC 1.0 banner + key '1' + left/right Shift+2 quote)"
