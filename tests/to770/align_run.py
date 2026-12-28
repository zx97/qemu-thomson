#!/usr/bin/env python3
"""Align the Pulsar II driver runs of QEMU and the Python reference.

Both sides execute the **same** image from PC=0: a list of

    JSR $BE2D     paint one column
    JSR $0F00     capture the two video banks ($02 dump opcode, then RTS)

so the instruction streams must be identical.  This tool records the CPU state
before every instruction on both sides and reports the first difference,
together with the disassembly of the faulting instruction.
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

LINE = re.compile(
    r"PC=([0-9a-fA-F]{4}) A=([0-9a-fA-F]{2}) B=([0-9a-fA-F]{2}) "
    r"X=([0-9a-fA-F]{4}) Y=([0-9a-fA-F]{4}) U=([0-9a-fA-F]{4}) "
    r"S=([0-9a-fA-F]{4}) DP=([0-9a-fA-F]{2}) CC=([0-9a-fA-F]{2})")
FIELDS = ("pc", "a", "b", "x", "y", "u", "s", "dp", "cc")


def qemu_states(path):
    out = []
    for line in Path(path).read_text(errors="replace").splitlines():
        m = LINE.search(line)
        if m:
            out.append(dict(zip(FIELDS, (int(x, 16) for x in m.groups()))))
    return out


def cpu_state(cpu):
    return {"pc": cpu.pc, "a": cpu.get_a(), "b": cpu.get_b(),
            "x": cpu.x, "y": cpu.y, "u": cpu.u, "s": cpu.s,
            "dp": cpu.dp, "cc": cpu.cc}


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
        driver += b"\xbd\xbe\x2d"     # JSR $BE2D
        driver += b"\xbd\x0f\x00"     # JSR $0F00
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
    while rom.cpu.pc != exit_pc:
        py.append(cpu_state(rom.cpu))
        if rom.cpu.pc == pt.DUMP:
            rom.cpu.pc += 1           # the reserved $02, no side effect
            continue
        rom.cpu.step()
        if len(py) > 30_000_000:
            raise SystemExit("python run did not finish")

    # ---- QEMU ------------------------------------------------------------
    out = Path("/dev/shm/align")
    out.mkdir(exist_ok=True)
    (out / "mem.bin").write_bytes(bytes(image))
    (out / "vram.bin").write_bytes(vram0)
    env = dict(os.environ)
    env.update({
        "TO770_BANKS": "1",
        "TO770_FRAME_DIR": str(out / "frames"),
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
    subprocess.run([str(ROOT / "qemu-thomson/upstream/build/qemu-system-6809"),
                    "-M", "to770", "-display", "none",
                    "-accel", "tcg,one-insn-per-tb=on",
                    "-d", "cpu", "-D", str(log)], env=env, check=False)
    qs = qemu_states(log)

    n = min(len(py), len(qs))
    print(f"python states {len(py)}, qemu states {len(qs)}, compare {n}")
    diffs = []
    pc_diff = None
    for k in range(n):
        if py[k]["pc"] != qs[k]["pc"] and pc_diff is None:
            pc_diff = k
        diff = [f for f in FIELDS if py[k][f] != qs[k][f]]
        if diff:
            diffs.append((k, diff))
    print(f"register differences: {len(diffs)} in {n} instructions")
    for k, diff in diffs[:6]:
        print(f"  #{k} fields {diff}: py "
              + " ".join(f"{f}={py[k][f]:x}" for f in diff)
              + " | qemu " + " ".join(f"{f}={qs[k][f]:x}" for f in diff))
        pc = py[k]["pc"]
        print(f"     at PC=${pc:04X}: {image[pc:pc+8].hex()}")
        for ins in d6809.disasm(image, 0, pc, pc + 10):
            print("       ", ins)
        start = max(0, k - 4)
        for st in py[start:k + 1]:
            print(f"       py PC=${st['pc']:04X} A={st['a']:02X} "
                  f"B={st['b']:02X} U={st['u']:04X} X={st['x']:04X} "
                  f"Y={st['y']:04X}")
        for st in qs[start:k + 1]:
            print(f"       q  PC=${st['pc']:04X} A={st['a']:02X} "
                  f"B={st['b']:02X} U={st['u']:04X} X={st['x']:04X} "
                  f"Y={st['y']:04X}")
    if pc_diff is None:
        print("PC sequence identical")
        return 0
    k = pc_diff
    print(f"first control-flow divergence at instruction {k}: "
          f"python PC=${py[k]['pc']:04X} qemu PC=${qs[k]['pc']:04X}")
    for name, seq in (("python", py), ("qemu", qs)):
        print(f" {name}: {seq[k]}")
    start = max(0, k - 6)
    for name, seq in (("python", py), ("qemu", qs)):
        print(f" last instructions ({name}):")
        for st in seq[start:k + 1]:
            print(f"   PC=${st['pc']:04X} CC={st['cc']:02X} "
                  f"A={st['a']:02X} B={st['b']:02X} "
                  f"X={st['x']:04X} Y={st['y']:04X} U={st['u']:04X}")
    pc = py[k]["pc"]
    print(f" code at ${pc:04X}: {image[pc:pc+8].hex()}")
    for ins in d6809.disasm(image, 0, pc, pc + 12):
        print("   ", ins)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
