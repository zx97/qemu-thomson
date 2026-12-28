#!/bin/sh
# TO8D cartridge-window RAM: when the RAM bank covers $0000-$3FFF
# ($E7E6 bit 5), writes need bit 6 too and the two 8 KB halves are swapped
# (DCMOTO TO8rombank/Mgetto8d/Mputto8d).  A synthetic BIOS ROM writes through
# the cartridge window and reads the same bytes through the $A000/$C000
# data window, which pins both the write-enable bit and the 8 KB swap.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
tmp=$(mktemp -d -p /dev/shm); trap 'rm -rf "$tmp"' EXIT

python3 - "$tmp/test.rom" <<'PY'
import sys

rom = bytearray(0x4000)
code = bytes.fromhex(
    "1a50"           # ORCC #$50 (mask IRQ/FIRQ)
    "8654b7e7e7"     # LDA #$54; STA $E7E7 (reg_sys1: enable $E7E5 banking)
    "8602b7e7e5"     # LDA #$02; STA $E7E5 (data window = bank 2)
    "8662b7e7e6"     # LDA #$62; STA $E7E6 (RAM covers $0000, write enable)
    "86aab70000"     # LDA #$AA; STA $0000
    "8655b72000"     # LDA #$55; STA $2000
    "b6c000b76000"   # LDA $C000; STA $6000 (swapped half: $AA)
    "b6a000b76001"   # LDA $A000; STA $6001 (other half: $55)
    "8622b7e7e6"     # LDA #$22; STA $E7E6 (bit 6 clear: write protected)
    "8611b70000"     # LDA #$11; STA $0000 (ignored)
    "b6c000b76002"   # LDA $C000; STA $6002 (still $AA)
    "8633b76003"     # LDA #$33; STA $6003 (sentinel)
    "20fe"           # BRA $
)
# Bank 1 holds the reset vector ($FFFE = $F000); code lives at $F000.
rom[0x3000:0x3000 + len(code)] = code
rom[0x3ffe:0x4000] = bytes([0xF0, 0x00])
with open(sys.argv[1], "wb") as f:
    f.write(rom)
PY

TO770_DUMP_MS=100 TO770_SAVE_RAM="$tmp/ram.bin" \
"$qemu" -M to8d -bios "$tmp/test.rom" \
    -display none -audio none -accel tcg,one-insn-per-tb=on -icount shift=10

python3 - "$tmp/ram.bin" <<'PY'
import sys

ram = open(sys.argv[1], "rb").read()
got = ram[0x6000:0x6004]
if got != b"\xaa\x55\xaa\x33":
    print(f"to8d cart RAM: FAIL (expected aa 55 aa 33, got {got.hex()})",
          file=sys.stderr)
    sys.exit(1)
print("to8d cart RAM: PASS (8 KB halves swapped, bit 6 write enable)")
PY
