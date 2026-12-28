#!/usr/bin/env python3
"""Snapshot/restore acceptance (M4): savevm mid-demo, loadvm back, compare
the next F12 frame hash.

Runs the TO8D HCL Mega Demo from its floppy, enters the demo, takes an F12
frame at 22 s, saves a VM snapshot with HMP savevm, lets the demo reach the
next F12 dump at 28 s (reference), loads the snapshot back and checks that
the replayed F12 dump at 28 s hashes identically.  The snapshot lives in a
temporary qcow2 drive; the floppy image is attached read-only.
"""
import hashlib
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
DISK = ROOT / "testdata/hcl-mega-demo/hcl-mega-demo_to8.fd"


def main():
    if not QEMU.exists():
        print("error: QEMU not built", file=sys.stderr)
        return 1
    if not (BIOS.exists() and BASIC.exists() and DISK.exists()):
        print("to8d snapshot: SKIP (TO8D ROMs or HCL image missing)")
        return 0
    qemu_img = shutil.which("qemu-img")
    if not qemu_img:
        print("to8d snapshot: SKIP (qemu-img not found)")
        return 0

    tmp = pathlib.Path(tempfile.mkdtemp(prefix="to8-snapshot-", dir="/dev/shm"))
    proc = None
    sock = None
    try:
        snap = tmp / "state.qcow2"
        subprocess.check_call(
            [qemu_img, "create", "-f", "qcow2", str(snap), "8M"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        keys = tmp / "keys.txt"
        keys.write_text(
            "4000 down SHIFT\n4100 down 1\n4400 up 1\n4500 up SHIFT\n"
            "22000 down F12\n22060 up F12\n"
            "28000 down F12\n28060 up F12\n")
        dumps = tmp / "dumps"
        dumps.mkdir()
        sock_path = tmp / "qmp.sock"
        env = dict(os.environ)
        env.update({
            "TO770_BASIC": str(BASIC),
            "TO770_KEY_SCRIPT": str(keys),
            "TO770_DUMP_DIR": str(dumps),
        })
        err = open(tmp / "stderr.log", "wb")
        proc = subprocess.Popen(
            [str(QEMU), "-M", "to8d", "-bios", str(BIOS),
             "-drive", "if=none,id=fd0,format=raw,readonly=on,file=%s" % DISK,
             "-drive", "if=none,id=snap,format=qcow2,file=%s" % snap,
             "-accel", "tcg,one-insn-per-tb=on", "-icount", "shift=12",
             "-audio", "none", "-display", "none",
             "-qmp", "unix:%s,server=on,wait=off" % sock_path],
            env=env, stdout=subprocess.DEVNULL, stderr=err)

        for _ in range(200):
            if sock_path.exists():
                break
            time.sleep(0.02)
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.connect(str(sock_path))
        fh = sock.makefile("rwb")
        fh.readline()               # QMP greeting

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

        def wait_file(path, timeout=25):
            end = time.time() + timeout
            while time.time() < end:
                if path.exists():
                    return True
                time.sleep(0.01)
            return False

        f1 = dumps / "dump_000_frame.bin"
        f2 = dumps / "dump_001_frame.bin"
        f3 = dumps / "dump_002_frame.bin"
        if not wait_file(f1):
            print("to8d snapshot: FAIL (no first F12 dump)", file=sys.stderr)
            return 1
        r = qmp({"execute": "human-monitor-command",
                 "arguments": {"command-line": "savevm snap1"}})
        if r.get("return"):
            print("to8d snapshot: FAIL (savevm: %s)" % r, file=sys.stderr)
            return 1
        if not wait_file(f2):
            print("to8d snapshot: FAIL (no second F12 dump)", file=sys.stderr)
            return 1
        ref_hash = hashlib.sha256(f2.read_bytes()).hexdigest()
        r = qmp({"execute": "human-monitor-command",
                 "arguments": {"command-line": "loadvm snap1"}})
        if r.get("return"):
            print("to8d snapshot: FAIL (loadvm: %s)" % r, file=sys.stderr)
            return 1
        if not wait_file(f3):
            print("to8d snapshot: FAIL (no replayed F12 dump)", file=sys.stderr)
            return 1
        got_hash = hashlib.sha256(f3.read_bytes()).hexdigest()
        qmp({"execute": "quit"})
        if got_hash != ref_hash:
            print("to8d snapshot: FAIL (frame %s, expected %s)" %
                  (got_hash, ref_hash), file=sys.stderr)
            return 1
        print("to8d snapshot: PASS (savevm/loadvm mid-demo, next frame "
              "hash identical %s)" % got_hash[:16])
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
