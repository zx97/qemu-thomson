#!/usr/bin/env python3
"""Clipboard acceptance (text screen): paste literal text through the
keyboard matrix (TO770_PASTE_TEXT test hook) and copy the displayed text
back out through the framebuffer OCR (Ctrl+Alt+C, printed with
TO770_COPY_DEBUG since the test is headless)."""
import json
import os
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent
QEMU = ROOT / "qemu-thomson/upstream/build/qemu-system-6809"
BIOS = ROOT / "testdata/to8/to8d.rom"
BASIC = ROOT / "testdata/to8/basic.rom"


def main():
    if not QEMU.exists():
        print("error: QEMU not built", file=sys.stderr)
        return 1
    if not (BIOS.exists() and BASIC.exists()):
        print("to8d clipboard: SKIP (TO8D ROMs missing)")
        return 0

    tmp = pathlib.Path(tempfile.mkdtemp(prefix="to8-clip-", dir="/dev/shm"))
    proc = None
    sock = None
    try:
        keys = tmp / "keys.txt"
        keys.write_text("4000 down SHIFT\n4100 down 1\n"
                        "4300 up 1\n4400 up SHIFT\n")
        sock_path = tmp / "qmp.sock"
        env = dict(os.environ)
        env.update({
            "THOMSON_NO_STATE": "1",
            "THOMSON_MUTE": "1",
            "TO8D_BASIC": str(BASIC),
            "TO770_BASIC": str(BASIC),
            "TO770_KEY_SCRIPT": str(keys),
            "TO770_PASTE_TEXT": "HELLO 42",
            "TO770_PASTE_MS": "6000",
            "TO770_COPY_DEBUG": "1",
        })
        err = open(tmp / "stderr.log", "wb")
        proc = subprocess.Popen(
            [str(ROOT / "play-to8d.sh"), "-display", "none", "-audio", "none",
             "-qmp", "unix:%s,server=on,wait=off" % sock_path],
            env=env, stdout=subprocess.DEVNULL, stderr=err)
        for _ in range(200):
            if sock_path.exists():
                break
            time.sleep(0.02)
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.connect(str(sock_path))
        fh = sock.makefile("rwb")
        fh.readline()

        def qmp(obj):
            fh.write((json.dumps(obj) + "\n").encode())
            fh.flush()
            while True:
                line = fh.readline()
                if not line:
                    raise RuntimeError("QMP closed")
                out = json.loads(line)
                if "event" not in out:
                    return out

        qmp({"execute": "qmp_capabilities"})
        time.sleep(9.0)
        qmp({"execute": "send-key",
             "arguments": {"keys": [
                 {"type": "qcode", "data": "ctrl"},
                 {"type": "qcode", "data": "alt"},
                 {"type": "qcode", "data": "c"}], "hold-time": 150}})
        time.sleep(0.8)
        qmp({"execute": "quit"})
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
        err.flush()
        log = (tmp / "stderr.log").read_text(errors="replace")
        # The copied text block is printed by TO770_COPY_DEBUG.
        marker = "clipboard text ("
        i = log.find(marker)
        if i < 0:
            print("to8d clipboard: FAIL (no screen text copied)",
                  file=sys.stderr)
            return 1
        copied = log[i:]
        if "BASIC 512 V1.0" not in copied or "HELLO 42" not in copied:
            print("to8d clipboard: FAIL (unexpected copied text)\n" + copied,
                  file=sys.stderr)
            return 1
        print("to8d clipboard: PASS (pasted 'HELLO 42' into BASIC, "
              "copied the screen text back)")
        return 0
    finally:
        if sock is not None:
            sock.close()
        if proc is not None and proc.poll() is None:
            proc.kill()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
