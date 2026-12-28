#!/usr/bin/env python3
"""Quick performance benchmark for the Thomson emulator.

Measures, on a headless TO8D boot:
  - real-time mode (-icount shift=12,align=on): host CPU usage and guest
    cycles per second;
  - unthrottled mode (-icount shift=12,align=off,sleep=off): the maximum
    guest speed the host can sustain (headroom over a 1 MHz machine).

Usage: tools/bench.py [seconds]
"""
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
ROOT = HERE.parent
QEMU = ROOT / "qemu-thomson/upstream/build/qemu-system-6809"
BIOS = ROOT / "testdata/to8/to8d.rom"
BASIC = ROOT / "testdata/to8/basic.rom"
CLK_TCK = os.sysconf("SC_CLK_TCK")


def proc_cpu_seconds(pid):
    try:
        fields = pathlib.Path("/proc/%d/stat" % pid).read_text().split()
    except OSError:
        return 0.0
    # utime and stime are fields 14 and 15 (1-based) after comm.
    return (int(fields[13]) + int(fields[14])) / CLK_TCK


def measure(extra_icount, seconds):
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="to8-bench-", dir="/dev/shm"))
    sock_path = tmp / "qmp.sock"
    proc = None
    try:
        env = dict(os.environ)
        env.update({"TO8D_BIOS": str(BIOS), "TO8D_BASIC": str(BASIC),
                    "THOMSON_MUTE": "1", "THOMSON_AUDIO": "none"})
        proc = subprocess.Popen(
            [str(QEMU), "-M", "to8d", "-bios", str(BIOS),
             "-accel", "tcg,one-insn-per-tb=on",
             "-icount", extra_icount, "-audio", "none", "-display", "none",
             "-qmp", "unix:%s,server=on,wait=off" % sock_path],
            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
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

        def cycles():
            out = qmp({"execute": "human-monitor-command",
                       "arguments": {"command-line": "info registers"}})
            text = out.get("return", "")
            return int(text.split("CY=")[1].split()[0], 16)

        qmp({"execute": "qmp_capabilities"})
        time.sleep(0.3)
        c0 = cycles()
        cpu0 = proc_cpu_seconds(proc.pid)
        t0 = time.time()
        time.sleep(seconds)
        dt = time.time() - t0
        c1 = cycles()
        cpu1 = proc_cpu_seconds(proc.pid)
        qmp({"execute": "quit"})
        proc.wait(timeout=5)
        return (c1 - c0) / dt, (cpu1 - cpu0) / dt * 100.0
    finally:
        if proc is not None and proc.poll() is None:
            proc.kill()
        shutil.rmtree(tmp, ignore_errors=True)


def main(argv):
    seconds = float(argv[0]) if argv else 3.0
    if not QEMU.exists() or not BIOS.exists() or not BASIC.exists():
        print("bench: SKIP (QEMU or TO8D ROMs missing)")
        return 0
    real_cyc, real_cpu = measure("shift=12,align=on", seconds)
    fast_cyc, fast_cpu = measure("shift=12,align=off,sleep=off", seconds)
    print("real-time  (shift=12,align=on)   : %8.0f cycles/s  host CPU %4.0f%%"
          % (real_cyc, real_cpu))
    print("unthrottled (shift=12,sleep=off) : %8.0f cycles/s  host CPU %4.0f%%"
          % (fast_cyc, fast_cpu))
    print("headroom over a 1 MHz machine    : %8.1fx" % (fast_cyc / 1e6))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
