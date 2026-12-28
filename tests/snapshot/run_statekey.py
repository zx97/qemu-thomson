#!/usr/bin/env python3
"""Save-state hotkey acceptance (M5): a launcher-attached state drive, F11
saves the internal snapshot, Shift+F11 restores it, and the machine keeps
running afterwards."""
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
        print("to8d statekey: SKIP (TO8D ROMs missing)")
        return 0
    if not shutil.which("qemu-img"):
        print("to8d statekey: SKIP (qemu-img not found)")
        return 0

    tmp = pathlib.Path(tempfile.mkdtemp(prefix="to8-statekey-", dir="/dev/shm"))
    proc = None
    sock = None
    try:
        states = tmp / "states"
        states.mkdir()
        sock_path = tmp / "qmp.sock"
        env = dict(os.environ)
        env.update({
            "THOMSON_STATE_DIR": str(states),
            "TO8D_BIOS": str(BIOS),
            "TO8D_BASIC": str(BASIC),
            "THOMSON_MUTE": "1",
            "THOMSON_AUDIO": "none",
        })
        err = open(tmp / "stderr.log", "wb")
        proc = subprocess.Popen(
            [str(ROOT / "play-to8d.sh"),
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
        time.sleep(0.8)

        # F11 saves; the launcher created states/to8d.qcow2.
        qmp({"execute": "send-key",
             "arguments": {"keys": [{"type": "qcode", "data": "f11"}]}})
        for _ in range(100):
            err.flush()
            if "savevm: saved snapshot 'quick'" in \
                    (tmp / "stderr.log").read_text(errors="replace"):
                break
            time.sleep(0.05)
        else:
            print("to8d statekey: FAIL (F11 did not save)", file=sys.stderr)
            return 1
        snaps = qmp({"execute": "human-monitor-command",
                     "arguments": {"command-line": "info snapshots"}})
        if "quick" not in snaps.get("return", ""):
            print("to8d statekey: FAIL (snapshot not listed)", file=sys.stderr)
            return 1
        if not (states / "to8d.qcow2").exists():
            print("to8d statekey: FAIL (state drive missing)", file=sys.stderr)
            return 1

        # Shift+F11 restores.
        qmp({"execute": "send-key",
             "arguments": {"keys": [
                 {"type": "qcode", "data": "shift"},
                 {"type": "qcode", "data": "f11"}]}})
        for _ in range(100):
            err.flush()
            if "loadvm: restored snapshot 'quick'" in \
                    (tmp / "stderr.log").read_text(errors="replace"):
                break
            time.sleep(0.05)
        else:
            print("to8d statekey: FAIL (Shift+F11 did not load)",
                  file=sys.stderr)
            return 1
        st = qmp({"execute": "query-status"}).get("return", {})
        if not st.get("running"):
            print("to8d statekey: FAIL (not running after load)",
                  file=sys.stderr)
            return 1
        qmp({"execute": "quit"})
        print("to8d statekey: PASS (F11 saves, Shift+F11 restores, "
              "machine running)")
        return 0
    finally:
        if sock is not None:
            sock.close()
        if proc is not None:
            try:
                proc.wait(timeout=5)
            except Exception:
                proc.kill()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
