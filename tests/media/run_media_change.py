#!/usr/bin/env python3
"""Runtime media changes (HMP `media_change`, the backend of the GTK
Machine > Change Media... entry): floppy .fd/.sap, cassette .k7/.wav,
SD .sd and MEMO7 cartridges, including attaching a controller on demand."""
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

TO8_BIOS = ROOT / "testdata/to8/to8d.rom"
MO5_BASIC = ROOT / "testdata/mo5/basic.rom"
TO770_ROM = ROOT / "testdata/to770/to770.rom"
SHADOW_FD = ROOT / "testdata/intheshadowofthomson/shadow.fd"
SHADOW_SAP = ROOT / "testdata/intheshadowofthomson/shadow.sap"
LA_LINEA_SD = ROOT / "testdata/linea/la-linea-110-monochrome_moto.sd"
MO5_FD = ROOT / "testdata/mo5/dos-5p25-mo5.fd"
SD_DISK_SD = ROOT / "testdata/sddisk/dos-3.5_mo5.sd"
MO5_K7 = ROOT / "testdata/mo5/pulsar-2_mo5.k7"
MO5_WAV = ROOT / "testdata/mo5/pulsar-2_mo5.wav"
TO770_BASIC_M7 = ROOT / "testdata/to770/basic.m7"


class Session:
    def __init__(self, tmp, name, args, env_extra=None):
        self.tmp = tmp
        self.name = name
        sock = tmp / (name + ".sock")
        self.errpath = tmp / (name + ".err")
        env = dict(os.environ)
        env.update({
            "THOMSON_MUTE": "1",
            "THOMSON_AUDIO": "none",
            "THOMSON_NO_STATE": "1",
        })
        env.update(env_extra or {})
        self.err = open(self.errpath, "wb")
        self.proc = subprocess.Popen(
            [str(QEMU)] + [str(a) for a in args] + [
                "-display", "none", "-audio", "none",
                "-qmp", f"unix:{sock},server=on,wait=off",
                "-accel", "tcg,one-insn-per-tb=on", "-icount", "shift=12"],
            cwd=str(ROOT), env=env,
            stdout=subprocess.DEVNULL, stderr=self.err)
        for _ in range(400):
            if sock.exists():
                break
            time.sleep(0.01)
        else:
            raise RuntimeError("QMP socket did not appear")
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect(str(sock))
        self.fh = self.sock.makefile("rwb")
        self.fh.readline()
        self.qmp({"execute": "qmp_capabilities"})

    def qmp(self, obj):
        self.fh.write((json.dumps(obj) + "\n").encode())
        self.fh.flush()
        while True:
            line = self.fh.readline()
            if not line:
                raise RuntimeError("QMP closed")
            msg = json.loads(line)
            if "event" not in msg:
                return msg

    def media_change(self, path):
        r = self.qmp({"execute": "human-monitor-command",
                      "arguments": {"command-line": f"media_change {path}"}})
        if "error" in r:
            raise RuntimeError("QMP error: %s" % r["error"])
        return r.get("return", "")

    def block_device(self, name):
        r = self.qmp({"execute": "query-block"})
        for dev in r.get("return", []):
            if dev.get("device") == name:
                return dev
        return None

    def close(self):
        try:
            self.qmp({"execute": "quit"})
        except Exception:
            pass
        self.fh.close()
        self.sock.close()
        try:
            self.proc.wait(timeout=5)
        except Exception:
            self.proc.kill()
        self.err.close()

    def stderr(self):
        return self.errpath.read_text(errors="replace")


def fail(msg):
    print(f"media change: FAIL ({msg})", file=sys.stderr)
    return False


def check_to8d(tmp):
    s = Session(tmp, "to8d", [
        "-M", "to8d", "-bios", TO8_BIOS,
        "-drive", f"if=none,id=fd0,format=raw,file={SHADOW_FD}"])
    try:
        if s.media_change(SHADOW_SAP):
            return fail("sap change reported an error")
        dev = s.block_device("fd0")
        ins = dev["inserted"]
        if ins["drv"] != "sap" or not ins["ro"] or \
                ins["image"]["virtual-size"] != 327680:
            return fail(f"sap medium state wrong: {ins['drv']} ro={ins['ro']} "
                        f"size={ins['image']['virtual-size']}")
        if s.media_change(SHADOW_FD):
            return fail("fd change reported an error")
        dev = s.block_device("fd0")
        ins = dev["inserted"]
        if ins["drv"] != "raw" or ins["ro"] or \
                ins["image"]["virtual-size"] != 327680:
            return fail(f"fd medium state wrong: {ins['drv']} ro={ins['ro']}")
        out = s.media_change(ROOT / "README.md")
        if "unsupported media format" not in out:
            return fail("unknown extension was not rejected")
        info = s.qmp({"execute": "human-monitor-command",
                      "arguments": {"command-line": "info media"}})
        media_info = info.get("return", "")
        for name in ("floppy:", "sd:", "cassette:"):
            if name not in media_info or "ops=" not in media_info:
                return fail("info media output incomplete")
        if "media: loaded" not in s.stderr():
            return fail("no load log")
    finally:
        s.close()
    # No -drive at startup: the backend must be created on demand.
    s = Session(tmp, "to8d-empty", ["-M", "to8d", "-bios", TO8_BIOS])
    try:
        if s.media_change(SHADOW_SAP):
            return fail("sap on empty drive failed")
        dev = s.block_device("fd0")
        if not dev or dev["inserted"]["drv"] != "sap" or \
                not dev["inserted"]["ro"]:
            return fail("on-demand fd0 backend did not open sap read-only")
        if s.media_change(SHADOW_FD):
            return fail("fd after sap failed")
        ins = s.block_device("fd0")["inserted"]
        if ins["drv"] != "raw" or ins["ro"]:
            return fail("raw after sap did not restore read-write")
    finally:
        s.close()
    # SDDRIVE itself is attached on demand when no SDDRIVE was configured.
    card = tmp / "sddrive-card.img"
    s = Session(tmp, "to8d-sd", ["-M", "to8d", "-bios", TO8_BIOS],
                {"TO770_SDD_DUMP_CARD": str(card)})
    try:
        if s.media_change(LA_LINEA_SD):
            return fail("sd load on to8d failed")
        if not card.exists() or card.stat().st_size < 512000:
            return fail("sddrive card dump missing or too small")
        if "media: loaded" not in s.stderr() or \
                "(SD card)" not in s.stderr():
            return fail("sd load not logged")
    finally:
        s.close()
    return True


def check_mo5(tmp):
    card = tmp / "sdmoto-card.img"
    s = Session(tmp, "mo5", ["-M", "mo5", "-bios", MO5_BASIC],
                {"TO770_SDMOTO_DUMP_CARD": str(card)})
    try:
        for path, kind in [
            (MO5_FD, "floppy"),
            (SD_DISK_SD, "SD card"),
            (MO5_K7, "cassette"),
            (MO5_WAV, "cassette"),
        ]:
            if s.media_change(path):
                return fail(f"{path.name} change failed")
        log = s.stderr()
        if log.count("media: loaded") != 4:
            return fail("mo5 load count wrong")
        if "(SD card)" not in log or "(cassette)" not in log or \
                "(floppy)" not in log:
            return fail("mo5 media kinds missing from log")
        if not card.exists() or card.stat().st_size < 512000:
            return fail("sdmoto card dump missing or too small")
        if "cassette:" not in log or "1200 baud" not in log:
            return fail("mo5 cassette not decoded at 1200 baud")
    finally:
        s.close()
    return True


def check_to770(tmp):
    s = Session(tmp, "to770", ["-M", "to770", "-bios", TO770_ROM])
    try:
        if s.media_change(TO770_BASIC_M7):
            return fail("MEMO7 cartridge load failed")
        out = s.media_change(MO5_WAV)
        if "TO7/70 .wav playback is not implemented" not in out:
            return fail(".wav on TO7/70 was accepted")
        if s.media_change(MO5_K7):
            return fail(".k7 on TO7/70 failed")
        log = s.stderr()
        if "(cartridge)" not in log or "900 baud" not in log:
            return fail("to770 media log wrong")
    finally:
        s.close()
    return True


def main():
    if not QEMU.exists():
        print("media change: SKIP (QEMU not built)")
        return 0
    needed = [TO8_BIOS, MO5_BASIC, TO770_ROM, SHADOW_FD, SHADOW_SAP,
              LA_LINEA_SD, MO5_FD, SD_DISK_SD, MO5_K7, MO5_WAV, TO770_BASIC_M7]
    missing = [p for p in needed if not p.exists()]
    if missing:
        print(f"media change: SKIP (missing {missing[0].name})")
        return 0
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="thomson-media-", dir="/dev/shm"))
    try:
        for check in (check_to8d, check_mo5, check_to770):
            if not check(tmp):
                return 1
        print("media change: PASS (sap/fd, k7/wav, sd, cartridges, "
              "on-demand controllers)")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
