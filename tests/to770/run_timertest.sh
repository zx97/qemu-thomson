#!/bin/sh
# MC6846 timer + IRQ test: 100 us continuous timer, three acknowledged IRQs.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

python3 "$here/gen_timertest.py" "$tmp/timer.rom" >/dev/null

if timeout 30 "$qemu" -M to770 -bios "$tmp/timer.rom" -display none -audio none \
        -accel tcg,one-insn-per-tb=on -icount shift=10; then
    echo "to770 timer: PASS (3 timer interrupts acknowledged)"
else
    echo "to770 timer: FAIL" >&2
    exit 1
fi
