#!/bin/sh
# Boot the real MO6 ROMs and reach the built-in menu.
#
# The ROMs are user-provided (testdata/, git-ignored): the 64 KB internal
# set is basic1.iw01 (32 KB, CRC e04c98fc) followed by basic128.iw02
# (32 KB, CRC f523ba0e).  The test is skipped when the ROM is absent or is
# not the MAME mo6 set.
#
# What the machine needs from the emulation, and what this test therefore
# guards: PIA0 port A must read back its output latch (the ROM changes the
# internal ROM bank and the video page with read-modify-write on $A7C0 and
# never programs DDRA), a control-register write must not store the
# interrupt flags (or IRQA1 stays set and the boot lives in the IRQ
# handler), the keyboard scan must use the eight lines carried by PRB
# (PIA0 PRA bit 3 stays low while the ROM scans, so the TO8 ninth-line
# rule hid every key), the MO6 bitmap must take the shape plane from
# ram+$0000 and the colour plane from ram+$2000, and the $C000-$EFFF
# window must not be masked: a 12 KB window is not a power of two, and
# masking it with $2FFF aliased $D000-$EFFF onto $C000-$CFFF, which only
# broke code that lives in the upper part (BASIC 128).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/mo6/basic.rom"
menu_hash=d6b3413d0b643527ad49e947ecfe1aa5a3e6ec3bb8ba8ed7a8f282eeea345281
# BASIC blinks its cursor on the 50 Hz tick: both phases are accepted.
basic1_hash_a=2bf4dddf1d92e5fc0ca49f0879a5909a777e2aa7f6589ff8a477e9e01a9bd0ca
basic1_hash_b=cdfd67e9a950f371a1dc5e8b396989eef9cff6258a0d68dc1236a74bd75ff168
# BASIC 128 blinks the cursor too: both phases are accepted.
basic128_hash_a=9ca1e3778df3d70d9ba7fa2a7b31d4c3c70c34679b61681fb3f0a0fc4c092fe3
basic128_hash_b=c4a1fa4fbddbc7a110b1319de39d7a86f8213c3c662c16ab4a4c57b6a9ac328f

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ]; then
    echo "mo6 boot: SKIP (no $rom)"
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
if [ "$crcs" != "e04c98fc f523ba0e" ]; then
    echo "mo6 boot: SKIP (ROM halves are $crcs, not MAME basic1/basic128)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

TO770_BASIC="$rom" TO770_DUMP_MS=3000 TO770_RENDER_DUMP="$tmp/menu.frame" \
    "$qemu" -M mo6 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10
got=$(sha256sum "$tmp/menu.frame" | cut -d' ' -f1)
if [ "$got" != "$menu_hash" ]; then
    echo "mo6 boot: menu hash $got, expected $menu_hash" >&2
    exit 1
fi

# The menu must take keys: "2" starts BASIC 1.0 (the second entry).
printf '4000 down 2\n4500 up 2\n' > "$tmp/keys"
TO770_BASIC="$rom" TO770_KEY_SCRIPT="$tmp/keys" TO770_DUMP_MS=6000 \
    TO770_RENDER_DUMP="$tmp/basic.frame" \
    "$qemu" -M mo6 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10
got=$(sha256sum "$tmp/basic.frame" | cut -d' ' -f1)
case "$got" in
    "$basic1_hash_a"|"$basic1_hash_b") ;;
    *)
        echo "mo6 boot: BASIC 1.0 hash $got, expected $basic1_hash_a/$basic1_hash_b" >&2
        exit 1
        ;;
esac

# "1" starts BASIC 128, which lives in the ROM's second half and runs its
# entry points in the $C000-$EFFF window.
printf '4000 down 1\n4400 up 1\n' > "$tmp/keys"
TO770_BASIC="$rom" TO770_KEY_SCRIPT="$tmp/keys" TO770_DUMP_MS=6200 \
    TO770_RENDER_DUMP="$tmp/basic128.frame" \
    "$qemu" -M mo6 -bios "$rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on -icount shift=10
got=$(sha256sum "$tmp/basic128.frame" | cut -d' ' -f1)
case "$got" in
    "$basic128_hash_a"|"$basic128_hash_b") ;;
    *)
        echo "mo6 boot: BASIC 128 hash $got, expected $basic128_hash_a/b" >&2
        exit 1
        ;;
esac

echo "mo6 boot: PASS (menu, '1' reaches BASIC 128, '2' reaches BASIC 1.0)"
