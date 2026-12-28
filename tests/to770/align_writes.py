#!/usr/bin/env python3
"""Compare every Pulsar II video write between QEMU and the Python reference.

Both sides run the same driver image from PC=0, so the executed instruction
stream is identical (verified by `align_run.py`).  This tool records each write
to the video window together with the PC of the store instruction, the selected
bank and the value, then reports the first difference.
"""

import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = Path(__file__).resolve().parents[2]
PULSAR_ENV = os.environ.get("PULSAR_II", "")
if not PULSAR_ENV:
    raise SystemExit("set PULSAR_II to the Pulsar II project tree")
PULSAR = Path(PULSAR_ENV)
GAME_CANDIDATES = (PULSAR / "work/extract/PULSAR.bin",
                   ROOT / "testdata/pulsar/PULSAR.bin")
sys.path.insert(0, str(PULSAR / "tools"))
sys.path.insert(0, str(HERE))

import analyze          # noqa: E402
import d6809            # noqa: E402
import pulsar_terrain as pt  # noqa: E402

WLINE = re.compile(r"W ([0-9a-f]{4}) ([0-9a-f]{2}) ([0-9a-f]{4}) ([0-9a-f]{2})")


def main(argv):
    frames = int(argv[1]) if len(argv) > 1 else 41
    binary, base = analyze.load(str(next(p for p in GAME_CANDIDATES if p.exists())))
    rom = pt.make_rom(binary, base, 1)
    mem0 = bytearray(rom.m.mem[:0x10000])
    vram0 = bytearray(0x4000)
    vram0[0x2000:0x4000] = bytes(rom.m.banks[1])
    vram0[0:0x2000] = bytes(rom.m.banks[0])
    regs = {"dp": pt.DP, "s": 0x3BFE, "cc": rom.cpu.cc,
            "x": rom.cpu.x, "y": rom.cpu.y, "u": rom.cpu.u,
            "a": rom.cpu.get_a(), "b": rom.cpu.get_b()}

    driver = bytearray()
    for _ in range(frames):
        driver += b"\xbd\xbe\x2d"
        driver += b"\xbd\x0f\x00"
    exit_pc = len(driver)
    driver += b"\x01"
    image = bytearray(mem0)
    image[:len(driver)] = driver
    image[pt.DUMP] = 0x02
    image[pt.DUMP + 1] = 0x39

    # ---- Python reference ------------------------------------------------
    rom.m.mem[:] = image
    rom.cpu.read_mem = rom.m.mem
    rom.cpu.pc = 0
    rom.cpu.dp = regs["dp"]
    rom.cpu.s = regs["s"]
    rom.cpu.cc = regs["cc"]
    rom.cpu.x = regs["x"]
    rom.cpu.y = regs["y"]
    rom.cpu.u = regs["u"]
    rom.cpu.d = (regs["a"] << 8) | regs["b"]

    py = []
    original_write = rom.m.write
    original_step = rom.cpu.step
    state = {"pc": 0}

    def step():
        state["pc"] = rom.cpu.pc
        original_step()

    def write(addr, value):
        if 0x4000 <= addr <= 0x5FFF:
            py.append((state["pc"], rom.m.prc & 0x1F, addr - 0x4000,
                       value & 0xFF))
        return original_write(addr, value)

    rom.cpu.step = step
    rom.cpu.write = write
    while rom.cpu.pc != exit_pc:
        if rom.cpu.pc == pt.DUMP:
            rom.cpu.pc += 1
            continue
        rom.cpu.step()

    # ---- QEMU ------------------------------------------------------------
    out = Path("/dev/shm/alignw")
    out.mkdir(exist_ok=True)
    (out / "mem.bin").write_bytes(bytes(image))
    (out / "vram.bin").write_bytes(vram0)
    env = dict(os.environ)
    env.update({
        "TO770_BANKS": "1",
        "TO770_FRAME_DIR": str(out / "frames"),
        "TO770_WRITE_LOG": "1",
        "TO770_IMAGE": str(out / "mem.bin"),
        "TO770_VRAM_IMAGE": str(out / "vram.bin"),
        "TO770_ENTRY": "0", "TO770_DP": hex(regs["dp"]),
        "TO770_S": hex(regs["s"]), "TO770_CC": hex(regs["cc"]),
        "TO770_X": hex(regs["x"]), "TO770_Y": hex(regs["y"]),
        "TO770_U": hex(regs["u"]), "TO770_A": hex(regs["a"]),
        "TO770_B": hex(regs["b"]),
    })
    (out / "frames").mkdir(exist_ok=True)
    log = out / "q.log"
    with open(log, "w") as fh:
        subprocess.run([str(ROOT / "qemu-thomson/upstream/build/qemu-system-6809"),
                        "-M", "to770", "-display", "none",
                        "-accel", "tcg,one-insn-per-tb=on"],
                       env=env, stderr=fh, check=False)
    qs = []
    for line in log.read_text(errors="replace").splitlines():
        m = WLINE.match(line)
        if m:
            pc, bank, addr, value = (int(x, 16) for x in m.groups())
            qs.append((pc, bank, addr, value))

    print(f"python writes {len(py)}, qemu writes {len(qs)}")
    n = min(len(py), len(qs))
    for k in range(n):
        if py[k] != qs[k]:
            print(f"first divergent write {k}:")
            print(f"  python {py[max(0,k-4):k+4]}")
            print(f"  qemu   {qs[max(0,k-4):k+4]}")
            pc = py[k][0]
            print(f"  instruction PC=${pc:04X}: {image[pc:pc+6].hex()}")
            for ins in d6809.disasm(image, 0, pc, pc + 6):
                print("   ", ins)
            prev = pc - 8
            print(f"  context from ${prev:04X}:")
            for ins in d6809.disasm(image, 0, prev, pc + 10):
                print("   ", ins)
            return 1
    if len(py) != len(qs):
        print("common prefix identical; tails:")
        print("  python", py[len(qs):len(qs) + 8])
        print("  qemu  ", qs[len(py):len(py) + 8])
        return 1
    print("all writes identical")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
