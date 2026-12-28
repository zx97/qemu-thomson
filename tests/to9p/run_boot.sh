#!/bin/sh
# Boot the real TO9+ ROMs and reach BASIC 512.
#
# The ROMs are user-provided (testdata/, git-ignored): monitor 16 KB
# (monitor.iw12, CRC 9e007126) and 64 KB of software (basic512.iw13 then
# basic1.iw14, CRCs f45e3592 and 31f44ec6).  The test is skipped when the
# monitor is absent or is the patched DCTO9P image, which cannot boot BASIC.
#
# Menu selection is Shift+1: the matrix position is '* 1' (AZERTY legend).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
monitor="$root/testdata/to9p/monitor.rom"
basic="$root/testdata/to9p/basic.rom"
menu_hash=34dacfbf92b539250aa148fbc507a820adbf77efb329d9b086c0fff2dd5964a5
# BASIC blinks its cursor on the 50 Hz tick: both phases are accepted.
basic_hash_a=fb059b52607410a68c0b1a79ff5c47304d16f5a57a41554c7fd96819d8536b41
basic_hash_b=ea0bf4fb4de0dcfbc25d91bab4d2a9757fe90c5fb83b731a3037c45ab533b9e1

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$monitor" ] || [ ! -e "$basic" ]; then
    echo "to9p boot: SKIP (no $monitor or $basic)"
    exit 0
fi
crc=$(python3 -c 'import sys,zlib; print("%08x" % (zlib.crc32(open(sys.argv[1],"rb").read()) & 0xffffffff))' "$monitor")
if [ "$crc" != 9e007126 ]; then
    echo "to9p boot: SKIP (monitor crc $crc is not MAME monitor.iw12)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

TO770_BASIC="$basic" TO770_DUMP_MS=3000 TO770_RENDER_DUMP="$tmp/menu.frame" \
    "$qemu" -M to9p -bios "$monitor" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10
got=$(sha256sum "$tmp/menu.frame" | cut -d' ' -f1)
if [ "$got" != "$menu_hash" ]; then
    echo "to9p boot: menu hash $got, expected $menu_hash" >&2
    exit 1
fi

printf '1500 down SHIFT\n1600 down 1\n1900 up 1\n2000 up SHIFT\n2600 down ENTER\n2900 up ENTER\n' \
    > "$tmp/keys"
TO770_BASIC="$basic" TO770_KEY_SCRIPT="$tmp/keys" TO770_DUMP_MS=7500 \
    TO770_RENDER_DUMP="$tmp/basic.frame" \
    "$qemu" -M to9p -bios "$monitor" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10
got=$(sha256sum "$tmp/basic.frame" | cut -d' ' -f1)
case "$got" in
    "$basic_hash_a"|"$basic_hash_b") ;;
    *)
        echo "to9p boot: BASIC hash $got, expected $basic_hash_a or $basic_hash_b" >&2
        exit 1
        ;;
esac

echo "to9p boot: PASS (menu + Shift+1 reaches BASIC 512)"
