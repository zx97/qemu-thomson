#!/usr/bin/env python3
"""Exercise the TO7/70 game port through `TO770_JOY`.

Each case holds one or two inputs and checks both PIA data registers:
directions on $E7CC and action buttons on $E7CD, active low.  Impossible
direction pairs (up+down, left+right) must read as released.
"""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
QEMU = ROOT / "qemu-thomson/upstream/build/qemu-system-6809"
TABLE_AT = 0x100


def main(argv):
    with tempfile.TemporaryDirectory(prefix="to770-joytest-", dir="/dev/shm") as td:
        return run_tests(Path(td) / "joytest.bin")


def run_tests(rom):
    subprocess.run([sys.executable, str(HERE / "gen_joytest.py"), str(rom)],
                   check=True, stdout=subprocess.DEVNULL)
    template = bytearray(rom.read_bytes())

    env = dict(os.environ)
    env["TO770_ENTRY"] = "0"
    cmd = [str(QEMU), "-M", "to770", "-kernel", str(rom), "-display", "none",
           "-accel", "tcg,one-insn-per-tb=on"]

    def run(keys, dirs, buttons):
        image = bytearray(template)
        image[TABLE_AT] = dirs
        image[TABLE_AT + 1] = buttons
        rom.write_bytes(bytes(image))
        e = dict(env)
        e.pop("TO770_JOY", None)
        if keys:
            e["TO770_JOY"] = keys
        proc = subprocess.run(cmd, env=e, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL)
        return proc.returncode

    # (TO770_JOY, expected directions, expected buttons)
    cases = [
        ("", 0xFF, 0xFF),
        ("UP", 0xFE, 0xFF),
        ("DOWN", 0xFD, 0xFF),
        ("LEFT", 0xFB, 0xFF),
        ("RIGHT", 0xF7, 0xFF),
        ("UP,LEFT", 0xFA, 0xFF),
        ("UP,DOWN", 0xFF, 0xFF),          # impossible pair
        ("LEFT,RIGHT", 0xFF, 0xFF),       # impossible pair
        ("P2UP", 0xEF, 0xFF),
        ("P2RIGHT", 0x7F, 0xFF),
        ("P2UP,P2LEFT", 0xAF, 0xFF),      # ~(0x10|0x40)
        ("FIRE", 0xFF, 0xBF),
        ("FIRE2", 0xFF, 0x7F),
        ("FIREB", 0xFF, 0xFB),
        ("FIREB2", 0xFF, 0xF7),
        ("UP,FIRE", 0xFE, 0xBF),
    ]

    failures = 0
    for keys, dirs, buttons in cases:
        if run(keys, dirs, buttons) != 0:
            print(f"gameport {keys or 'idle'!r}: expected "
                  f"dirs={dirs:02x} buttons={buttons:02x}", file=sys.stderr)
            failures += 1

    if failures:
        print(f"gameport: {failures}/{len(cases)} cases failed",
              file=sys.stderr)
        return 1
    print(f"gameport: {len(cases)} cases pass")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
