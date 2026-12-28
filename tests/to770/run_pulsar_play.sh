#!/bin/sh
# Pulsar II playable acceptance.
#
# Gameplay cases boot through the monitor (TO770_BOOT=monitor): the game calls
# the monitor's BIOS entry points (GETC, keyboard scan), so without it the
# keyboard and the game port never reach it.  The direct boot only proves that
# the image runs on its own.
#
# Frames are the rendered palette indices (640x200: the device renders the
# real 640-dot line, so every 320-mode dot is written twice).  The three
# "screen" hashes pin the exact picture at a fixed guest time; the movement
# and fire checks compare two runs sampled at the *same* guest time with and
# without the input, which is what makes them meaningful.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
qemu="$root/qemu-thomson/upstream/build/qemu-system-6809"
monitor="$root/testdata/to770/to770.rom"
game="$root/testdata/pulsar/PULSAR.bin"

title_hash=2d80a81fa3878c1609d71207b50609085abbb50e1ffb12a21f4ab63a2e742787
start_hash=d4e1a5c4b1491bab456ae65d77904e092ffa605456f32d42e3705ba6958dcbc0
level_hash=b0e77edcd3d405f83299d912085177b8d8fdf51091e263d87062840aa591e411

[ -x "$qemu" ] || { echo "error: QEMU not built" >&2; exit 1; }
if [ ! -e "$monitor" ] || [ ! -e "$game" ]; then
    echo "to770 pulsar: SKIP (monitor or game image missing)"
    exit 0
fi

tmp=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$tmp"' EXIT

run() {
    name=$1
    ms=$2
    shift 2
    TO770_RUN="$game" TO770_DUMP_MS=$ms \
    TO770_VRAM_DUMP="$tmp/$name.vram" TO770_RENDER_DUMP="$tmp/$name.frame" \
        env "$@" "$qemu" -M to770 -bios "$monitor" -display none -audio none \
        -accel tcg,one-insn-per-tb=on -icount shift=10
}

hash() {
    sha256sum "$tmp/$1.frame" | cut -d' ' -f1
}

expect() {
    name=$1
    want=$2
    got=$(hash "$name")
    if [ "$got" != "$want" ]; then
        echo "to770 pulsar: $name hash $got, expected $want" >&2
        exit 1
    fi
}

printf '1000 down 1\n1100 up 1\n' > "$tmp/one.txt"
printf '1000 down 1\n1100 up 1\n1500 down UP\n3000 up UP\n' > "$tmp/oneup.txt"
printf '1000 down 1\n1100 up 1\n4000 down FIRE\n5000 up FIRE\n' > "$tmp/onefire.txt"

# 1. The image runs on its own (no monitor, no key): it draws its title.
run direct 1200
expect direct "$title_hash"

# 2. Through the monitor: title screen, keyboard start, stick movement.
run title 4000 TO770_BOOT=monitor
expect title "$title_hash"
python3 "$here/check_render.py" "$tmp/title.vram" "$tmp/title.frame" >/dev/null

run start 3000 TO770_BOOT=monitor TO770_KEY_SCRIPT="$tmp/one.txt"
expect start "$start_hash"

run up 3000 TO770_BOOT=monitor TO770_KEY_SCRIPT="$tmp/oneup.txt"
if [ "$(hash up)" = "$start_hash" ]; then
    echo "to770 pulsar: the ship did not move with UP" >&2
    exit 1
fi

# 3. Fire: same guest time with and without the button, once the game runs.
run nofire 4600 TO770_BOOT=monitor TO770_KEY_SCRIPT="$tmp/one.txt"
run fire 4600 TO770_BOOT=monitor TO770_KEY_SCRIPT="$tmp/onefire.txt"
if [ "$(hash fire)" = "$(hash nofire)" ]; then
    echo "to770 pulsar: FIRE had no effect" >&2
    exit 1
fi

# 4. Level selection with the stick held from reset.
run level 4000 TO770_BOOT=monitor TO770_KEYS=LEFT
expect level "$level_hash"

echo "to770 pulsar: PASS (start, stick, fire, level selection)"
