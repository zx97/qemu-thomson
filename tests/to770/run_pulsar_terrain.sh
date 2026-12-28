#!/bin/sh
# Byte-exact Pulsar II terrain test: Python state -> QEMU $BE2D -> VRAM compare.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
level=${1:-1}

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }

# The driver image is built with the Pulsar II project's own harness
# (tools/rom_terrain.py): without that tree there is no reference to compare
# against, so skip instead of failing.
pulsar=${PULSAR_II:-}
if [ ! -f "$pulsar/tools/rom_terrain.py" ]; then
    echo "to770 terrain: SKIP (Pulsar II project tree not found; set PULSAR_II)"
    exit 0
fi
game=""
for candidate in "$pulsar/work/extract/PULSAR.bin" "$root/testdata/pulsar/PULSAR.bin"; do
    [ -e "$candidate" ] && { game=$candidate; break; }
done
if [ -z "$game" ]; then
    echo "to770 terrain: SKIP (no PULSAR.bin; set PULSAR_II or add testdata/pulsar/PULSAR.bin)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

python3 "$here/pulsar_terrain.py" "$level" "$tmp"

set -a
. "$tmp/env.sh"
set +a
export TO770_BANKS=1
export TO770_IMAGE="$tmp/mem.bin"
export TO770_VRAM_IMAGE="$tmp/vram.bin"
export TO770_FRAME_DIR="$tmp/qemu_frames"
mkdir -p "$TO770_FRAME_DIR"

"$qemu" -M to770 -display none -audio none -accel tcg,one-insn-per-tb=on

python3 "$here/compare_frames.py" "$tmp/qemu_frames" "$tmp/expected_frames"
