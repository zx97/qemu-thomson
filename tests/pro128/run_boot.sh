#!/bin/sh
# Boot the real Olivetti Prodest PC 128 ROMs and reach the built-in menu.
#
# The ROMs are user-provided (testdata/, git-ignored): the 64 KB internal
# set is pro128.iw01 (32 KB, CRC c5896603) followed by basico.iw02
# (32 KB, CRC 7c9a0174).  The test is skipped when the ROM is absent or is
# not the MAME pro128 set.
#
# What the machine needs from the emulation, and what this test therefore
# guards: PIA0 port A must read back its output latch (the ROM changes the
# internal ROM bank and the video page with read-modify-write on $A7C0 and
# never programs DDRA), a control-register write must not store the
# interrupt flags (or IRQA1 stays set and the boot lives in the IRQ
# handler), the keyboard scan must use the eight lines carried by PRB
# (PIA0 PRA bit 3 stays low while the ROM scans, so the TO8 ninth-line
# rule hid every key), the PC 128 bitmap must take the shape plane from
# ram+$0000 and the colour plane from ram+$2000, and the $C000-$EFFF
# window must not be masked: a 12 KB window is not a power of two, and
# masking it with $2FFF aliased $D000-$EFFF onto $C000-$CFFF, which only
# broke code that lives in the upper part (SIMIV BASIC 128).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/pro128/basic.rom"
menu_hash=3c7a5ef312f1a540e6a98ff7784e89a7706cd3ca28f9b41cba9843e228edb7f8
# BASIC blinks its cursor on the 50 Hz tick: both phases are accepted.
basic1_hash_a=8758813d053fb56fc862e58102134e958c5aa161af1abc6152130f634dfd39ac
basic1_hash_b=5491c83dc387ab6912b05a9a58529d491fe11c4f2729f463784d0d1e8e7baf43
# BASIC 128 blinks the cursor too: both phases are accepted.
basic128_hash_a=987f77fa3fdc05013f04da4b06d1ab12b2308e4bfd93499f570ccce5b7fb889e
basic128_hash_b=2a88584af8943dc0ccf80dbd0e4b8ccef82ca1a1813ca4603fe303bb56f87601

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ]; then
    echo "pro128 boot: SKIP (no $rom)"
    exit 0
fi
crcs=$(python3 - "$rom" <<'PY'
import sys, zlib
d = open(sys.argv[1], 'rb').read()
if len(d) < 0x10000:
    print('short')
else:
    print('%08x %08x' % (zlib.crc32(d[:0x8000]) & 0xffffffff,
                         zlib.crc32(d[0x8000:0x10000]) & 0xffffffff))
PY
)
if [ "$crcs" != "c5896603 7c9a0174" ]; then
    echo "pro128 boot: SKIP (ROM halves are $crcs, not MAME pro128/basico)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

TO770_BASIC="$rom" TO770_DUMP_MS=3000 TO770_RENDER_DUMP="$tmp/menu.frame" \
    "$qemu" -M pro128 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10
got=$(sha256sum "$tmp/menu.frame" | cut -d' ' -f1)
if [ "$got" != "$menu_hash" ]; then
    echo "pro128 boot: menu hash $got, expected $menu_hash" >&2
    exit 1
fi

# The menu must take keys: "2" starts BASIC 1.0 (the second entry).
printf '4000 down 2\n4500 up 2\n' > "$tmp/keys"
TO770_BASIC="$rom" TO770_KEY_SCRIPT="$tmp/keys" TO770_DUMP_MS=6000 \
    TO770_RENDER_DUMP="$tmp/basic.frame" \
    "$qemu" -M pro128 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10
got=$(sha256sum "$tmp/basic.frame" | cut -d' ' -f1)
case "$got" in
    "$basic1_hash_a"|"$basic1_hash_b") ;;
    *)
        echo "pro128 boot: BASIC 1.0 hash $got, expected $basic1_hash_a/$basic1_hash_b" >&2
        exit 1
        ;;
esac

# "1" starts BASIC 128, which lives in the ROM's second half and runs its
# entry points in the $C000-$EFFF window.
printf '4000 down 1\n4400 up 1\n' > "$tmp/keys"
TO770_BASIC="$rom" TO770_KEY_SCRIPT="$tmp/keys" TO770_DUMP_MS=6200 \
    TO770_RENDER_DUMP="$tmp/basic128.frame" \
    "$qemu" -M pro128 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10
got=$(sha256sum "$tmp/basic128.frame" | cut -d' ' -f1)
case "$got" in
    "$basic128_hash_a"|"$basic128_hash_b") ;;
    *)
        echo "pro128 boot: BASIC 128 hash $got, expected $basic128_hash_a/b" >&2
        exit 1
        ;;
esac

echo "pro128 boot: PASS (menu, '1' reaches SIMIV BASIC 128, '2' reaches SIMIV BASIC 1.0)"
