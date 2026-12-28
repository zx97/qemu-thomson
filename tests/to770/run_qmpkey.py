#!/usr/bin/env python3
"""Check the host keyboard path (UI -> Linux keycode -> matrix -> GETC).

QMP `send-key` goes through the same input subsystem as the GTK/SDL window:
the UI delivers Linux keycodes, which the machine must translate to QEMU key
codes before touching the matrix.  The test boot the monitor and the game,
presses "1" for one second and checks that the title screen gave way to the
game.
"""

import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
QEMU = ROOT / "qemu-thomson/upstream/build/qemu-system-6809"
MONITOR = ROOT / "testdata/to770/to770.rom"
GAME = ROOT / "testdata/pulsar/PULSAR.bin"
TITLE_HASH = "2d80a81fa3878c1609d71207b50609085abbb50e1ffb12a21f4ab63a2e742787"


def main(argv):
    if not QEMU.exists() or not MONITOR.exists() or not GAME.exists():
        print("to770 keyboard host: SKIP (emulator, monitor or game missing)")
        return 0

    tmp = Path(tempfile.mkdtemp(prefix="to770-qmp-", dir="/dev/shm"))
    try:
        return run_qmp(tmp)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def run_qmp(tmp):
    sock_path = tmp / "qmp.sock"
    frame = tmp / "frame.bin"

    env = dict(os.environ)
    env.update({
        "TO770_RUN": str(GAME),
        "TO770_BOOT": "monitor",
        # Dump before the monitor starts the game on its own (~2000 ms of
        # guest time): the frame can only leave the title screen early if
        # the QMP key actually reached the guest.
        "TO770_DUMP_MS": "1500",
        "TO770_RENDER_DUMP": str(frame),
    })
    proc = subprocess.Popen(
        [str(QEMU), "-M", "to770", "-bios", str(MONITOR),
         "-accel", "tcg,one-insn-per-tb=on", "-icount", "shift=10,align=on",
         "-audio", "none", "-display", "none",
         "-qmp", "unix:%s,server=on,wait=off" % sock_path],
        env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    for _ in range(100):
        if sock_path.exists():
            break
        time.sleep(0.05)
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.connect(str(sock_path))
    fh = sock.makefile("rwb")
    fh.readline()                       # greeting

    def qmp(obj):
        fh.write((json.dumps(obj) + "\n").encode())
        fh.flush()
        return json.loads(fh.readline().decode())

    qmp({"execute": "qmp_capabilities"})
    # Press as soon as the channel is up: with -icount shift=10 the guest
    # runs about four times faster than wall time, so the 1500 ms dump is
    # only ~375 ms away.
    qmp({"execute": "send-key",
         "arguments": {"keys": [{"type": "qcode", "data": "1"}],
                       "hold-time": 1000}})

    proc.wait(timeout=60)
    sock.close()
    if not frame.exists():
        print("to770 keyboard host: FAIL (no frame)", file=sys.stderr)
        return 1

    import hashlib
    got = hashlib.sha256(frame.read_bytes()).hexdigest()
    if got == TITLE_HASH:
        print("to770 keyboard host: FAIL (still on the title screen)",
              file=sys.stderr)
        return 1
    print("to770 keyboard host: PASS (QMP key reached the guest)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
