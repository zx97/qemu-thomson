#!/bin/sh
# SDDRIVE on TO9+ (M3): the real controller firmware boots a .sd video and
# streams it over CMD18, like on the TO8D.  Uses the La Linea monochrome
# stream (testdata, not shipped).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
sd="$root/testdata/linea/la-linea-110-monochrome_moto.sd"
[ -e "$sd" ] || { echo "to9p sddrive: SKIP (La Linea .sd missing)"; exit 0; }
[ -e "$root/testdata/sddrive/sddrive_control.bin" ] || {
    echo "to9p sddrive: SKIP (sddrive_control.bin missing)"; exit 0; }
[ -e "$root/testdata/to9p/monitor.rom" ] || {
    echo "to9p sddrive: SKIP (TO9+ monitor ROM missing)"; exit 0; }
tmp=$(mktemp -d -p /dev/shm); trap 'rm -rf "$tmp"' EXIT

THOMSON_NO_STATE=1 TO770_DUMP_MS=34000 TO770_SDD_LOG=1 \
TO770_RENDER_DUMP="$tmp/f.bin" TO770_PALETTE_DUMP="$tmp/p.bin" \
    "$root/play-sd-to9p.sh" "$sd" -display none -audio none > "$tmp/log" 2>&1 || true

if ! grep -q "CMD18" "$tmp/log"; then
    echo "to9p sddrive: FAIL (no CMD18 stream)" >&2
    tail -5 "$tmp/log" >&2
    exit 1
fi
python3 - "$tmp/f.bin" "$tmp/p.bin" <<'PY'
import os, sys
if not os.path.exists(sys.argv[1]):
    print("to9p sddrive: FAIL (no rendered frame)", file=sys.stderr)
    sys.exit(1)
frame = open(sys.argv[1], 'rb').read()
if len(frame) != 128000:
    print(f"to9p sddrive: FAIL (bad frame size {len(frame)})", file=sys.stderr)
    sys.exit(1)
nz = sum(1 for b in frame if b)
kinds = len(set(frame))
# La Linea is a monochrome line drawing: mostly black with a few thousand
# lit pixels.  A BASIC text screen (the old CSE bug: the extension stayed
# selected and hijacked BASIC) has nearly every pixel lit.
if nz < 2000 or nz > 20000 or kinds != 2:
    print(f"to9p sddrive: FAIL (not the video frame: {nz} pixels, "
          f"{kinds} levels)", file=sys.stderr)
    sys.exit(1)
print(f"to9p sddrive: PASS (CMD18 stream, {nz} lit pixels, {kinds} levels)")
PY
