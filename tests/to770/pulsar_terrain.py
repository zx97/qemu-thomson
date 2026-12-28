#!/usr/bin/env python3
"""Prepare a QEMU state for the full Pulsar II terrain level.

The reference frames are produced by running the **same driver** as QEMU on
the Pulsar II project's 6809 interpreter: a sequence of

    JSR $BE2D        paint one column
    JSR $E7F0        capture the two video banks

so the stack contents and return addresses are identical on both sides.  The
harness's own `Rom.call` (sentinel return) is only used to count the frames.
"""

import json
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PULSAR_ENV = os.environ.get("PULSAR_II", "")
if not PULSAR_ENV:
    raise SystemExit("set PULSAR_II to the Pulsar II project tree")
PULSAR = Path(PULSAR_ENV)
sys.path.insert(0, str(PULSAR / "tools"))

# The game image comes from the Pulsar II project when it is present (the
# extracted container), otherwise from the local test data; the test is
# skipped by run_pulsar_terrain.sh when neither exists.
GAME_CANDIDATES = (PULSAR / "work/extract/PULSAR.bin",
                   ROOT / "testdata/pulsar/PULSAR.bin")

import analyze          # noqa: E402
import oracle_fix        # noqa: F401  (MC6809 LEA flag correction)
import rom_terrain as rt  # noqa: E402

BASE = 0xA000
ENTRY = 0xBE2D
SENTINEL = rt.SENTINEL
DP = rt.DP
DUMP = 0x0F00

BIOS_STUBS = {
    0xE803: bytes([0x39]),                    # RTS
    0xE806: bytes([0x5F, 0x39]),              # CLRB; RTS
    0xE809: bytes([0x1C, 0xFE, 0x39]),        # ANDCC #$FE; RTS
}


def make_rom(binary, base, level):
    rom = rt.Rom(binary, base)
    rom.build_banks()
    rom.set_level(level)
    for address, stub in BIOS_STUBS.items():
        rom.m.mem[address:address + len(stub)] = stub
    return rom


def main(argv):
    if len(argv) != 3:
        print(f"usage: {argv[0]} LEVEL OUTDIR", file=sys.stderr)
        return 2
    level = int(argv[1])
    out = Path(argv[2])
    out.mkdir(parents=True, exist_ok=True)
    limit = int(os.environ.get("TO770_LIMIT", "0"))

    game = next((p for p in GAME_CANDIDATES if p.exists()), None)
    if game is None:
        raise SystemExit("no PULSAR.bin (set PULSAR_II or add "
                         "testdata/pulsar/PULSAR.bin)")
    binary, base = analyze.load(str(game))
    if base != BASE:
        raise SystemExit(f"unexpected load address ${base:04X}")
    end = rt.level_end(binary, base, level)

    # Frame count from the project's own harness (sentinel return).
    counter = make_rom(binary, base, level)
    count = 0
    while counter.stream_pointer() < end:
        counter.call(ENTRY)
        count += 1
        if count > 2000:
            raise SystemExit("level never reached its end")
    if limit:
        count = min(count, limit)

    # Driver reference: identical code and stack to the QEMU driver.
    rom = make_rom(binary, base, level)
    initial_mem = bytearray(rom.m.mem[:0x10000])
    initial_vram = bytearray(0x4000)
    initial_vram[0x2000:0x4000] = bytes(rom.m.banks[1])
    initial_vram[0x0000:0x2000] = bytes(rom.m.banks[0])
    regs = {
        "entry": 0x0000,
        "dp": DP,
        "s": 0x3BFE,
        "cc": rom.cpu.cc,
        "x": rom.cpu.x,
        "y": rom.cpu.y,
        "u": rom.cpu.u,
        "a": rom.cpu.get_a(),
        "b": rom.cpu.get_b(),
    }

    driver = bytearray()
    for _ in range(count):
        driver += b"\xbd\xbe\x2d"   # JSR $BE2D
        driver += b"\xbd\x0f\x00"   # JSR $0F00 (capture)
    driver += b"\x01"               # exit

    image = bytearray(initial_mem)
    image[:len(driver)] = driver
    image[DUMP] = 0x02               # reserved dump opcode
    image[DUMP + 1] = 0x39           # RTS

    # Run the driver on the Python CPU.  `read_mem` is the flat image; the
    # game's VRAM writes go through Machine.write into the bank array.
    rom.m.mem[:] = image
    rom.cpu.read_mem = rom.m.mem
    rom.cpu.pc = 0
    rom.cpu.dp = DP
    rom.cpu.s = 0x3BFE
    rom.cpu.cc = regs["cc"]
    rom.cpu.x = regs["x"]
    rom.cpu.y = regs["y"]
    rom.cpu.u = regs["u"]
    rom.cpu.d = (regs["a"] << 8) | regs["b"]

    frames = []
    colours = []
    states = []
    zps = []
    steps = 0
    final = len(driver) - 1
    while rom.cpu.pc != final:
        if rom.cpu.pc == DUMP:
            frames.append(bytes(rom.m.banks[1]))
            colours.append(bytes(rom.m.banks[0]))
            states.append({
                "pc": rom.cpu.pc, "a": rom.cpu.get_a(), "b": rom.cpu.get_b(),
                "x": rom.cpu.x, "y": rom.cpu.y, "u": rom.cpu.u,
                "s": rom.cpu.s, "dp": rom.cpu.dp, "cc": rom.cpu.cc,
            })
            zps.append(bytes(rom.m.mem[0xcc00:0xcd00]))
            rom.cpu.pc += 1   # skip the reserved $02, execute RTS next
            continue
        rom.cpu.step()
        steps += 1
        if steps > 20_000_000:
            raise SystemExit("driver did not finish")

    expected = out / "expected_frames"
    expected.mkdir(exist_ok=True)
    for i, (shape, colour, zp) in enumerate(zip(frames, colours, zps)):
        (expected / f"shape_{i:04d}.bin").write_bytes(shape)
        (expected / f"colour_{i:04d}.bin").write_bytes(colour)
        (expected / f"zp_{i:04d}.bin").write_bytes(zp)

    (out / "states.json").write_text(json.dumps(states, indent=2) + "\n")
    (out / "mem.bin").write_bytes(bytes(image))
    (out / "vram.bin").write_bytes(initial_vram)
    (out / "regs.json").write_text(json.dumps(regs, indent=2) + "\n")
    (out / "env.sh").write_text(
        "".join(f"TO770_{k.upper()}=0x{v:x}\n" for k, v in regs.items()))
    (out / "info.json").write_text(json.dumps({
        "level": level,
        "frames": len(frames),
        "steps": steps,
        "shape_writes": rom.m.bank_writes[1],
        "colour_writes": rom.m.bank_writes[0],
    }, indent=2) + "\n")

    print(f"level {level}: {len(frames)} frames, {steps} instructions")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
