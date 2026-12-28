#!/bin/sh
# SAP decoder (TO8D): the block driver must turn a .sap container into the
# same flat .fd image as the reference conversion.  Uses the Shadow of
# Thomson disk, which ships both formats.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
sap="$root/testdata/intheshadowofthomson/shadow.sap"
fd="$root/testdata/intheshadowofthomson/shadow.fd"

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$sap" ] || [ ! -e "$fd" ]; then
    echo "to8d sap: SKIP (test data missing)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

# The driver decodes at open time; kill QEMU once the dump exists.
SAP_DUMP="$tmp/decoded.fd" timeout 5 "$qemu" -M to8d \
    -bios "$root/testdata/to8/to8d.rom" \
    -drive if=none,id=fd0,format=sap,file="$sap" \
    -display none -audio none -accel tcg,one-insn-per-tb=on -icount shift=12 \
    >/dev/null 2>&1 || true

if [ ! -e "$tmp/decoded.fd" ]; then
    echo "to8d sap: FAIL (no decoded image)" >&2
    exit 1
fi
if ! cmp -s "$tmp/decoded.fd" "$fd"; then
    echo "to8d sap: FAIL (decoded image differs from the reference .fd)" >&2
    exit 1
fi
echo "to8d sap: PASS (SAP decoded to the reference .fd)"
