#!/bin/sh
# MEMO7 bank decoder test: 2 banks, read/write bank select, code mirrored.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

python3 "$here/gen_carttest.py" "$tmp/cart.bin" >/dev/null

if TO770_ENTRY=0x100 timeout 20 "$qemu" -M to770 -kernel "$tmp/cart.bin" \
        -display none -audio none -accel tcg,one-insn-per-tb=on; then
    echo "to770 cart: PASS (bank select by read and write)"
else
    echo "to770 cart: FAIL" >&2
    exit 1
fi
