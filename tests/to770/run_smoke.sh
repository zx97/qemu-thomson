#!/bin/sh
# M1 smoke: boot the synthetic TO7/70 monitor ROM on -M to770.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }

python3 "$here/gen_smoke.py" >/dev/null

"$qemu" -M to770 -bios "$here/smoke.rom" -display none -audio none \
    -accel tcg,one-insn-per-tb=on

echo "to770 smoke: PASS"
