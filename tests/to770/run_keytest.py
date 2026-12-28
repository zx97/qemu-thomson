#!/usr/bin/env python3
"""Exercise the TO7/70 keyboard matrix in QEMU.

Builds `gen_keytest.py`'s scanning ROM, patches the expected row bytes for one
key, runs QEMU with `TO770_KEYS` set to that key, and expects a clean exit.
The key list is parsed from the C table in `hw/6809/to770.c`, so the test
covers exactly what the machine implements.
"""

import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
QEMU = ROOT / "qemu-thomson/upstream/build/qemu-system-6809"
TABLE_RE = re.compile(
    r'\{\s*"([^"]+)",\s*Q_KEY_CODE_(\w+),\s*(\d+),\s*(\d+)\s*\}')
TABLE_AT = 0x100


def parse_keys():
    src = (ROOT / "qemu-thomson/overlay/hw/thomson/to770.c").read_text()
    start = src.index("to770_key_defs[]")
    end = src.index("};", start)
    keys = []
    for name, code, col, row in TABLE_RE.findall(src[start:end]):
        keys.append((name, int(col), int(row)))
    return keys


def main(argv):
    with tempfile.TemporaryDirectory(prefix="to770-keytest-", dir="/dev/shm") as td:
        return run_tests(Path(td) / "keytest.bin")


def run_tests(rom):
    subprocess.run([sys.executable, str(HERE / "gen_keytest.py"), str(rom)],
                   check=True, stdout=subprocess.DEVNULL)
    template = bytearray(rom.read_bytes())

    env = dict(os.environ)
    env["TO770_ENTRY"] = "0"
    cmd = [str(QEMU), "-M", "to770", "-kernel", str(rom), "-display", "none",
           "-accel", "tcg,one-insn-per-tb=on"]

    def run(keys, expected):
        image = bytearray(template)
        for col, value in enumerate(expected):
            image[TABLE_AT + col] = value
        rom.write_bytes(bytes(image))
        e = dict(env)
        e.pop("TO770_KEYS", None)
        if keys:
            e["TO770_KEYS"] = keys
        proc = subprocess.run(cmd, env=e, stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL)
        return proc.returncode

    full = [0xFF] * 8
    failures = 0

    if run("", full) != 0:
        print("idle matrix: expected exit 0", file=sys.stderr)
        failures += 1

    seen = set()
    keys = parse_keys()
    for name, col, row in keys:
        if (col, row) in seen:
            continue
        seen.add((col, row))
        expected = list(full)
        expected[col] = (~(1 << row)) & 0xFF
        if run(name, expected) != 0:
            print(f"key {name} ({col},{row}): expected exit 0",
                  file=sys.stderr)
            failures += 1

    # Negative control: holding one key must not satisfy another cell.
    if keys:
        name, col, row = keys[0]
        other = (col + 1) % 8
        expected = list(full)
        expected[other] = (~(1 << row)) & 0xFF
        if run(name, expected) == 0:
            print(f"negative control for {name}: false match", file=sys.stderr)
            failures += 1

    total = len(seen) + 2
    if failures:
        print(f"keyboard: {failures}/{total} cases failed", file=sys.stderr)
        return 1
    print(f"keyboard: {total} cases pass ({len(seen)} matrix cells)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
