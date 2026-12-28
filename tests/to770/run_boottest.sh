#!/bin/sh
# Boot the real TO7/70 monitor and check the rendered screen.
#
# The ROM is the user's (testdata/, git-ignored): the test is skipped when it
# is absent.  Timing is deterministic: virtual clock with -icount shift=10
# (~1 us per instruction, a 1 MHz 6809).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
rom="$root/testdata/to770/to770.rom"
# Hashes of the rendered palette-index frame (640x200: the device renders the
# real 640-dot line, so every 320-mode dot is written twice).  The previous
# values predated the 640-dot raster; the frames themselves are unchanged and
# check_render.py decodes them from the VRAM dump byte for byte.
boot_hash=a721aff077bdcd12f4c816cc0c805854c5a11523a7f1c9daa6001d1a97f7c48c
key1_hash=69d7a771a26debbbf755fe15bdeceebe822483ff65b4d7598d4e00f6333f60c7

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$rom" ]; then
    echo "to770 boot: SKIP (no $rom)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

run() {
    keys=$1
    name=$2
    TO770_DUMP_MS=3000 TO770_KEYS="$keys" \
    TO770_VRAM_DUMP="$tmp/$name.vram" TO770_RENDER_DUMP="$tmp/$name.frame" \
        "$qemu" -M to770 -bios "$rom" -display none -audio none \
        -accel tcg,one-insn-per-tb=on -icount shift=10
}

run "" boot
got=$(sha256sum "$tmp/boot.frame" | cut -d' ' -f1)
if [ "$got" != "$boot_hash" ]; then
    echo "to770 boot: screen hash $got, expected $boot_hash" >&2
    exit 1
fi
python3 "$here/check_render.py" "$tmp/boot.vram" "$tmp/boot.frame" >/dev/null

run "1" key1
got=$(sha256sum "$tmp/key1.frame" | cut -d' ' -f1)
if [ "$got" != "$key1_hash" ]; then
    echo "to770 boot: key-1 screen hash $got, expected $key1_hash" >&2
    exit 1
fi

echo "to770 boot: PASS (boot screen + key '1' via the matrix)"
