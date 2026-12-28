#!/usr/bin/env python3
"""Drive a running QEMU over QMP: send key events, take screenshots.

Used to exercise the emulator the way a user does (UI input path) instead
of the deterministic TO770_KEY_SCRIPT hooks.
"""
import json, os, socket, subprocess, time, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
QEMU = ROOT / "qemu-thomson/upstream/build/qemu-system-6809"

QC = {  # QEMU key names
    "shift": "shift", "ctrl": "ctrl", "alt": "alt", "meta": "meta_l",
    "ret": "ret", "spc": "spc", "esc": "esc",
}


class Qmp:
    def __init__(self, sock):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        for _ in range(200):
            try:
                self.s.connect(sock)
                break
            except OSError:
                time.sleep(0.05)
        else:
            raise RuntimeError("qmp connect failed")
        self.f = self.s.makefile("rwb")
        self.f.readline()               # greeting
        self.cmd({"execute": "qmp_capabilities"})

    def cmd(self, o):
        self.f.write((json.dumps(o) + "\n").encode())
        self.f.flush()
        while True:
            r = json.loads(self.f.readline().decode())
            if "return" in r or "error" in r:
                return r

    def key(self, down, name):
        self.cmd({"execute": "input-send-event", "arguments": {"events": [
            {"type": "key", "data": {"down": down,
                                     "key": {"type": "qcode", "data": name}}}]}})

    def tap(self, name, hold=0.08):
        self.key(True, name)
        time.sleep(hold)
        self.key(False, name)

    def shot(self, path):
        self.cmd({"execute": "screendump", "arguments": {"filename": str(path)}})
        return Path(path)


def ppm_to_png(ppm, png):
    import struct, zlib
    d = Path(ppm).read_bytes()
    parts = d.split(b"\n", 3)
    assert parts[0] == b"P6", parts[0]
    w, h = map(int, parts[1].split())
    px = parts[3]
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += px[y * w * 3:(y + 1) * w * 3]
    def chunk(k, data):
        return (struct.pack(">I", len(data)) + k + data +
                struct.pack(">I", zlib.crc32(k + data) & 0xffffffff))
    out = b"\x89PNG\r\n\x1a\n"
    out += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    out += chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    out += chunk(b"IEND", b"")
    Path(png).write_bytes(out)


def screen_stats(ppm):
    d = Path(ppm).read_bytes()
    parts = d.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    px = parts[3]
    from collections import Counter
    c = Counter(px[i:i+3] for i in range(0, len(px), 3))
    return w, h, c


def start(disk=None, qmp="/dev/shm/to8qmp.sock", extra=()):
    for p in (qmp, "/dev/shm/to8qmp.ppm"):
        try: os.unlink(p)
        except FileNotFoundError: pass
    env = dict(os.environ)
    env["TO770_BASIC"] = str(ROOT / "testdata/to8/basic.rom")
    args = [str(QEMU), "-M", "to8d", "-bios", str(ROOT / "testdata/to8/to8d.rom"),
            "-accel", "tcg,one-insn-per-tb=on", "-icount", "shift=12,align=on",
            "-display", "none", "-audio", "none",
            "-qmp", f"unix:{qmp},server=on,wait=off"]
    if disk:
        args += ["-drive", f"if=none,id=fd0,format=raw,file={disk}"]
    args += list(extra)
    p = subprocess.Popen(args, env=env, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL)
    return p, Qmp(qmp)


if __name__ == "__main__":
    print("module: import me")
