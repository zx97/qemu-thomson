#!/bin/sh
# SDDRIVE (M3): the real controller firmware must boot a .sd video and stream
# it over CMD18, and a disk-image .sd with AUTO.BAT must launch it from BASIC.
# Uses the La Linea monochrome stream and the local Megasofts disk 1
# (testdata, not shipped).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
sd="$root/testdata/linea/la-linea-110-monochrome_moto.sd"
[ -e "$sd" ] || { echo "to8d sddrive: SKIP (La Linea .sd missing)"; exit 0; }
[ -e "$root/testdata/sddrive/sddrive_control.bin" ] || {
    echo "to8d sddrive: SKIP (sddrive_control.bin missing)"; exit 0; }
tmp=$(mktemp -d -p /dev/shm); trap 'rm -rf "$tmp"' EXIT

THOMSON_NO_STATE=1 TO770_DUMP_MS=34000 TO770_SDD_LOG=1 \
TO770_RENDER_DUMP="$tmp/f.bin" TO770_PALETTE_DUMP="$tmp/p.bin" \
    "$root/play-sd.sh" "$sd" -display none -audio none > "$tmp/log" 2>&1 || true

if ! grep -q "CMD18" "$tmp/log"; then
    echo "to8d sddrive: FAIL (no CMD18 stream)" >&2
    tail -5 "$tmp/log" >&2
    exit 1
fi
video=$(python3 - "$tmp/f.bin" <<'PY'
import sys
frame = open(sys.argv[1], 'rb').read()
if len(frame) != 128000:
    print(f"FAIL (bad frame size {len(frame)})", file=sys.stderr)
    sys.exit(1)
nz = sum(1 for b in frame if b)
kinds = len(set(frame))
if nz < 2000 or kinds < 2:
    print(f"FAIL (blank video, {nz} pixels, {kinds} levels)", file=sys.stderr)
    sys.exit(1)
print(f"CMD18 stream, {nz} lit pixels, {kinds} levels")
PY
) || exit 1

megasd="$root/testdata/megasoft_to8/megasofts01_to8.sd"
if [ -e "$megasd" ]; then
    THOMSON_NO_STATE=1 TO770_SPEED=400 TO770_DUMP_MS=30000 \
    TO770_RENDER_DUMP="$tmp/mega.bin" TO770_PALETTE_DUMP="$tmp/megap.bin" \
        "$root/play-sd.sh" "$megasd" -display none -audio none \
        > "$tmp/mega.log" 2>&1 || true
    mega=$(python3 - "$tmp/mega.bin" <<'PY'
import sys
from pathlib import Path
p = Path(sys.argv[1])
if not p.exists():
    print("FAIL (no Megasofts frame)", file=sys.stderr)
    sys.exit(1)
frame = p.read_bytes()
if len(frame) != 128000:
    print(f"FAIL (bad Megasofts frame size {len(frame)})", file=sys.stderr)
    sys.exit(1)
nz = sum(1 for b in frame if b)
kinds = len(set(frame))
if nz < 4000 or kinds < 4:
    print(f"FAIL (Megasofts menu missing: {nz} pixels, {kinds} levels)",
          file=sys.stderr)
    sys.exit(1)
print(f"{nz} menu pixels, {kinds} colours")
PY
    ) || {
        tail -5 "$tmp/mega.log" >&2
        exit 1
    }
    echo "to8d sddrive: PASS ($video, Megasofts AUTO.BAT: $mega)"
    exit 0
fi

echo "to8d sddrive: PASS ($video)"
